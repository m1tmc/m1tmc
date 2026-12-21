// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramData.hpp"
#include "control/programs/DeliveryContext.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <ranges>

namespace m1tmc {

using std::string;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

string operation_id() {
    unsigned char bytes[16];

    if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
        throw std::runtime_error("Unable to allocate a delivery identity.");
    }

    string result;
    for (auto byte : bytes) {
        result += "0123456789abcdef"[byte >> 4];
        result += "0123456789abcdef"[byte & 15];
    }

    return result;
}

struct DeliveryQueue::Worker {
    struct Run {
        string id;
        std::map<string, WebhookBinding> bindings;
        std::atomic<bool> cancelled = false;
        DeliveryStats stats;
        std::promise<DeliveryStats> settled;
        std::shared_future<DeliveryStats> result = settled.get_future().share();
    };

    struct Job {
        std::shared_ptr<Run> run;
        string node;
        string destination;
        string body;
        string id;
        Clock::time_point created;
        Clock::time_point due;
        int attempts = 0;
    };

    struct Limit {
        Clock::time_point admission;
        Clock::time_point next;
        bool disabled = false;
    };

    std::mutex mutex;
    std::condition_variable changed;
    std::map<string, std::shared_ptr<Run>> runs;
    std::map<string, Limit> limits;
    std::deque<std::pair<string, DeliveryStats>> retired;
    std::map<string, std::shared_ptr<Run>> cancelling;
    std::vector<WebhookReceipt> recent;
    std::deque<Job> queue;
    std::size_t bytes = 0;
    DeliveryStats total;
    Clock::time_point global;
    bool stopped = false;
    std::thread thread;

    bool reserve_destinations(const std::map<string, WebhookBinding>& bindings) {
        constexpr std::size_t maximum_destinations = 256;
        std::size_t missing = 0;

        for (const auto& [id, binding] : bindings) {
            if (!binding.attempt || binding.interval_ms < 1000 || binding.interval_ms > 3600000 || id.empty()) {
                return false;
            }

            const auto existing = limits.find(id);
            if (existing == limits.end()) {
                ++missing;
            } else if (existing->second.disabled) {
                return false;
            }
        }

        if (limits.size() + missing > maximum_destinations) {
            const auto now = Clock::now();
            std::erase_if(limits, [&](const auto& entry) {
                const auto& [id, limit] = entry;
                const auto uses = [&](const auto& run) { return run.second->bindings.contains(id); };
                return !limit.disabled &&
                    limit.next <= now &&
                    limit.admission <= now &&
                    !bindings.contains(id) &&
                    std::ranges::none_of(runs, uses) &&
                    std::ranges::none_of(cancelling, uses);
            });

            if (limits.size() + missing > maximum_destinations) {
                return false;
            }
        }

        for (const auto& [id, binding] : bindings) {
            limits.try_emplace(id);
        }

        return true;
    }

    void retire(Run& run) {
        if (retired.size() == 64) {
            retired.pop_front();
        }

        retired.emplace_back(run.id, run.stats);
        run.settled.set_value(run.stats);
    }

    void count(Run& run, std::uint64_t DeliveryStats::*field) {
        ++(total.*field);
        ++(run.stats.*field);
    }

    void record(const Job& job, string state, int code = 0) {
        if (recent.size() == 64) {
            recent.erase(recent.begin());
        }

        recent.push_back({job.run->id, job.node, job.destination, std::move(state), job.attempts, code});
    }

    void finish(Job& job, std::uint64_t DeliveryStats::*field, const string& message, int status = 0) {
        count(*job.run, field);
        record(job, message, status);
        bytes -= job.body.size();

        if (!job.run->stats.pending() && cancelling.erase(job.run->id)) {
            retire(*job.run);
        }
    }

    void respond(Job& job, const WebhookResponse& response) {
        auto& run = *job.run;
        const auto& binding = run.bindings.at(job.destination);
        const auto now = std::chrono::ceil<milliseconds>(Clock::now());
        auto& limit = limits.at(job.destination);
        const auto code = response.status;
        const bool acknowledged = code >= 200 && code < 300 && !response.network_error && !response.timed_out;
        const bool uncertain = !acknowledged && (response.network_error || response.timed_out || response.cancelled || run.cancelled);

        global = std::max<Clock::time_point>(global, now + 250ms);
        limit.next = now + std::max(milliseconds(binding.interval_ms), milliseconds(response.retry_after_ms));

        if (response.exhausted) {
            limit.next = std::max<Clock::time_point>(limit.next, now + std::max(1000ms, milliseconds(response.reset_after_ms)));
        }

        if (code == 429) {
            count(run, &DeliveryStats::rate_limited);
            const auto retry = now + std::max(1000ms, milliseconds(response.retry_after_ms));
            limit.next = std::max<Clock::time_point>(limit.next, retry);

            if (response.global_limit) {
                global = std::max<Clock::time_point>(global, retry);
            }
        }

        if (uncertain) {
            count(run, &DeliveryStats::uncertain);
        }

        const bool retry = code == 429 || (code >= 500 && code < 600) || (uncertain && binding.retry_uncertain);

        if (acknowledged) {
            finish(job, &DeliveryStats::succeeded, "HTTP success acknowledged by destination", code);
        } else if (run.cancelled || response.cancelled) {
            finish(job, &DeliveryStats::cancelled, "Cancelled after attempt. Acceptance is unconfirmed.", code);
        } else if (!code && !uncertain) {
            finish(job, &DeliveryStats::failed, "Connection credentials unavailable. Reconfigure or unlock secure storage.");
        } else if (retry && job.attempts < 3 && now - job.created < 60s) {
            count(run, &DeliveryStats::retried);
            job.due = now + (job.attempts == 1 ? 1s : 2s);
            record(job, "Retry scheduled. Duplicate delivery is possible.", code);
            queue.push_back(std::move(job));
        } else {
            limit.disabled = code == 401 || code == 403 || code == 404;
            finish(job, &DeliveryStats::failed, uncertain ? "Network error. Acceptance is unconfirmed." : "HTTP request failed", code);
        }
    }

    void work() {
        boost::asio::io_context context;
        delivery_context = &context;
        std::unique_lock lock(mutex);

        while (!stopped) {
            const auto now = Clock::now();
            auto wake = Clock::time_point::max();
            auto next = queue.begin();

            for (; next != queue.end(); ++next) {
                const auto& limit = limits.at(next->destination);
                const auto due = std::max({next->due, global, limit.next});
                wake = std::min({wake, due, next->created + 60s});

                if (now >= wake || limit.disabled) {
                    break;
                }
            }

            if (next == queue.end()) {
                if (queue.empty()) {
                    changed.wait(lock);
                } else {
                    changed.wait_until(lock, wake);
                }

                continue;
            }

            auto job = std::move(*next);
            queue.erase(next);

            if (now - job.created >= 60s) {
                finish(job, &DeliveryStats::expired, "Expired in the delivery queue");
                continue;
            }

            if (limits.at(job.destination).disabled) {
                finish(job, &DeliveryStats::failed, "Destination disabled");
                continue;
            }

            ++job.attempts;
            count(*job.run, &DeliveryStats::attempted);
            record(job, "Attempting HTTP request");
            lock.unlock();

            WebhookResponse response;
            try {
                response = job.run->bindings.at(job.destination).attempt(job.body, job.id, job.run->cancelled);
            } catch (...) {
                response.network_error = true;
            }

            lock.lock();
            respond(job, response);
        }

        delivery_context = nullptr;
    }
};

DeliveryQueue::DeliveryQueue() : worker(std::make_unique<Worker>()) {
    worker->thread = std::thread(&Worker::work, worker.get());
}

DeliveryQueue::~DeliveryQueue() {
    {
        std::lock_guard lock(worker->mutex);
        worker->stopped = true;

        for (auto& [id, run] : worker->runs) {
            run->cancelled = true;
        }

        worker->changed.notify_one();
    }

    worker->thread.join();
}

bool DeliveryQueue::begin(const string& run, std::map<string, WebhookBinding> bindings) {
    std::lock_guard lock(worker->mutex);

    if (run.empty() || worker->runs.contains(run) || worker->cancelling.contains(run) || worker->runs.size() >= 32 || bindings.empty() || bindings.size() > 8) {
        return false;
    }

    if (!worker->reserve_destinations(bindings)) {
        return false;
    }

    auto state = std::make_shared<Worker::Run>();
    state->id = run;
    state->bindings = std::move(bindings);
    worker->runs.emplace(run, std::move(state));
    return true;
}

bool DeliveryQueue::authorized(const string& run) const {
    std::lock_guard lock(worker->mutex);
    const auto found = worker->runs.find(run);

    return found != worker->runs.end() && std::ranges::none_of(found->second->bindings, [&](const auto& entry) {
        return worker->limits.at(entry.first).disabled;
    });
}

std::shared_future<DeliveryStats> DeliveryQueue::end(const string& run) {
    std::lock_guard lock(worker->mutex);

    if (!worker->runs.contains(run)) {
        const auto pending = worker->cancelling.find(run);
        return pending == worker->cancelling.end() ? std::shared_future<DeliveryStats>{} : pending->second->result;
    }

    const auto state = worker->runs.at(run);
    state->cancelled = true;

    std::erase_if(worker->queue, [&](auto& job) {
        if (job.run->id != run) {
            return false;
        }

        worker->finish(job, &DeliveryStats::cancelled, "Cancelled before further attempts");
        return true;
    });

    if (state->stats.pending()) {
        worker->cancelling.emplace(run, state);
    } else {
        worker->retire(*state);
    }

    worker->runs.erase(run);
    worker->changed.notify_one();
    return state->result;
}

void DeliveryQueue::enable(const string& connection) {
    std::lock_guard lock(worker->mutex);

    if (worker->limits.contains(connection)) {
        worker->limits.at(connection).disabled = false;
    }
}

bool DeliveryQueue::submit(const string& run, const string& node, const string& connection, WebhookKind kind, string body) {
    std::lock_guard lock(worker->mutex);
    const auto found = worker->runs.find(run);

    if (found == worker->runs.end()) {
        return false;
    }

    auto& state = *found->second;

    if (!state.bindings.contains(connection) || state.bindings.at(connection).kind != kind || body.empty() || body.size() > 16384) {
        worker->count(state, &DeliveryStats::invalid);
        return false;
    }

    const auto now = Clock::now();
    auto& limit = worker->limits.at(connection);

    if (limit.disabled || now < limit.admission || now < limit.next) {
        worker->count(state, &DeliveryStats::throttled);
        return false;
    }

    if (worker->total.pending() >= 64 || worker->bytes + body.size() > 256 * 1024) {
        worker->count(state, &DeliveryStats::overflow);
        return false;
    }

    const auto size = body.size();
    worker->queue.push_back({found->second, node, connection, std::move(body), operation_id(), now, now});
    limit.admission = now + milliseconds(state.bindings.at(connection).interval_ms);
    worker->bytes += size;
    worker->count(state, &DeliveryStats::accepted);
    worker->record(worker->queue.back(), "Accepted into delivery queue");
    worker->changed.notify_one();
    return true;
}

DeliveryStats DeliveryQueue::stats(const string& run) const {
    std::lock_guard lock(worker->mutex);

    if (run.empty()) {
        return worker->total;
    }

    if (worker->runs.contains(run)) {
        return worker->runs.at(run)->stats;
    }

    if (const auto pending = worker->cancelling.find(run); pending != worker->cancelling.end()) {
        return pending->second->stats;
    }

    for (const auto& [id, stats] : std::views::reverse(worker->retired)) {
        if (id == run) {
            return stats;
        }
    }

    return {};
}

std::vector<WebhookReceipt> DeliveryQueue::receipts() const {
    std::lock_guard lock(worker->mutex);
    return worker->recent;
}

}
