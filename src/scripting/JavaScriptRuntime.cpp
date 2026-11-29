// SPDX-License-Identifier: MPL-2.0

#include "scripting/JavaScriptRuntime.hpp"

#include "scripting/JavaScriptEngine.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::lock_guard;
using std::size_t;
using std::string;
using std::unexpected;
using Clock = std::chrono::steady_clock;

JavaScriptRuntime::JavaScriptRuntime(JavaScriptLimits limits, std::uint64_t proxy_generation, SchedulerClock clock)
    : state(std::make_shared<State>(limits, proxy_generation, clock ? std::move(clock) : SchedulerClock(Clock::now))) {
    if (
        !limits.memory_bytes ||
        !limits.stack_bytes ||
        !limits.source_bytes ||
        !limits.packet_bytes ||
        !limits.queued_tasks ||
        !limits.queued_bytes ||
        !limits.callbacks ||
        !limits.jobs_per_turn ||
        !limits.messages ||
        !limits.message_bytes ||
        !limits.timers ||
        !limits.packet_waits ||
        !limits.sessions ||
        !limits.module_files ||
        !limits.module_bytes ||
        !limits.value_bytes ||
        limits.call_timeout.count() <= 0 ||
        limits.call_timeout > std::chrono::minutes(1) ||
        limits.stack_bytes > 256 * 1024 ||
        limits.turn_time.count() <= 0 ||
        limits.turn_time > std::chrono::minutes(1)
    ) {
        throw std::invalid_argument("JavaScript resource budgets must be positive and finite.");
    }
}

JavaScriptRuntime::~JavaScriptRuntime() {
    close();
}

JavaScriptRuntime::Result JavaScriptRuntime::start() {
    lock_guard lifecycle_lock(lifecycle_mutex);
    {
        lock_guard lock(state->mutex);
        if (state->started || state->cancelled) {
            return unexpected("JavaScript runtime cannot be restarted.");
        }
        state->started = true;
    }

    std::promise<Result> startup;
    auto initialized = startup.get_future();

    try {
        worker = std::thread([owner = state, startup = std::move(startup)]() mutable {
            owner->run(std::move(startup));
        });
    } catch (const std::exception& error) {
        state->stop();
        return unexpected(error.what());
    }

    return initialized.get();
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::load(string source, string filename) {
    State::Task task;
    task.kind = State::Kind::Load;
    task.bytes = sizeof(State::Task) + source.size() + filename.size();
    task.source = std::move(source);
    task.filename = std::move(filename);

    return state->submit_with_result(std::move(task));
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::load_file(std::filesystem::path path) {
    State::Task task;
    task.kind = State::Kind::Load;
    task.from_file = true;
    task.filename = path.generic_string();
    task.bytes = sizeof(State::Task) + task.filename.size();

    return state->submit_with_result(std::move(task));
}

std::future<JavaScriptRuntime::CallResult> JavaScriptRuntime::invoke(string function, json input, string filename) {
    State::Task task;
    task.kind = State::Kind::Call;
    task.call_completion = std::make_unique<std::promise<CallResult>>();
    auto future = task.call_completion->get_future();

    try {
        std::size_t count = 0;
        std::size_t text_bytes = 0;

        const auto account = [&](std::size_t bytes) {
            if (bytes > state->limits.value_bytes - text_bytes) {
                return false;
            }

            text_bytes += bytes;

            return true;
        };

        const auto validate = [&](const auto& visit, const json& value, unsigned depth) -> bool {
            if (++count > 4096 || depth > 32 || value.is_binary() || value.is_discarded()) {
                return false;
            }
            if (value.is_string() && !account(value.get_ref<const string&>().size())) {
                return false;
            }

            if (value.is_object()) {
                for (const auto& item : value.items()) {
                    if (!account(item.key().size())) {
                        return false;
                    }
                }
            }

            if (value.is_number()) {
                const auto number = value.get<double>();
                if (!std::isfinite(number) || (std::trunc(number) == number && std::abs(number) > 9007199254740991.0)) {
                    return false;
                }
            }

            if (value.is_structured()) {
                for (const auto& child : value) {
                    if (!visit(visit, child, depth + 1)) {
                        return false;
                    }
                }
            }

            return true;
        };

        if (!validate(validate, input, 0)) {
            task.reject("Call input must be finite JSON data with safe integers, at most 32 levels and 4096 values.");
            return future;
        }

        task.source = std::move(function);
        task.filename = std::move(filename);
        task.input = input.dump();

        if (task.input.size() > state->limits.value_bytes) {
            task.reject("Call input exceeds the value byte limit.");
            return future;
        }

        task.bytes = sizeof(State::Task) + task.source.size() + task.input.size() + task.filename.size();
        state->submit(task);
    } catch (const std::exception& error) {
        task.reject("Could not submit JavaScript call: " + string(error.what()));
    }

    return future;
}

bool JavaScriptRuntime::publish(const PlayPacketEvent& event) {
    return state->publish(event);
}

JavaScriptRuntime::PacketSink JavaScriptRuntime::packet_sink() const {
    return [owner = std::weak_ptr<State>(state)](const PlayPacketEvent& event) {
        const auto locked = owner.lock();
        return locked && locked->publish(event);
    };
}

JavaScriptRuntime::SessionSink JavaScriptRuntime::session_sink() const {
    return [owner = std::weak_ptr<State>(state)](const PlayPacketSessionEvent& event) {
        const auto locked = owner.lock();
        return locked && locked->publish_session(event);
    };
}

JavaScriptRuntime::LossSink JavaScriptRuntime::loss_sink() const {
    return [owner = std::weak_ptr<State>(state)](bool lifecycle) {
        if (const auto locked = owner.lock()) {
            locked->notify_loss(lifecycle);
        }
    };
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::synchronize() {
    return state->submit_with_result(State::Task{});
}

void JavaScriptRuntime::cancel() {
    state->stop();
}

void JavaScriptRuntime::close() {
    state->stop();

    lock_guard lock(lifecycle_mutex);
    if (worker.joinable()) {
        worker.join();
    } else {
        lock_guard state_lock(state->mutex);
        state->status.stopped = true;
    }
}

std::vector<JavaScriptMessage> JavaScriptRuntime::take_messages() {
    lock_guard lock(state->mutex);
    std::vector<JavaScriptMessage> result;
    result.reserve(state->messages.size());

    while (!state->messages.empty()) {
        result.push_back(std::move(state->messages.front()));
        state->messages.pop_front();
    }

    return result;
}

JavaScriptSnapshot JavaScriptRuntime::snapshot() const {
    lock_guard lock(state->mutex);
    auto result = state->status;
    result.queued_tasks = state->queue.size();

    return result;
}

JavaScriptRuntime::State::State(JavaScriptLimits limits, std::uint64_t proxy_generation, SchedulerClock clock)
    : limits(limits), proxy_generation(proxy_generation), clock(std::move(clock)) {
}

void JavaScriptRuntime::State::run(std::promise<Result> startup) {
    bool announced = false;

    try {
        Engine engine(*this);
        const auto initialized = engine.initialize();
        startup.set_value(initialized);
        announced = true;

        if (!initialized) {
            message(true, initialized.error());
            stop();
        }

        std::uint64_t observed_loss = 0;
        bool last_timer = false;

        while (!cancelled) {
            std::optional<Task> task;
            std::optional<std::uint64_t> timer;
            bool lost = false;
            bool call_expired = false;

            {
                std::unique_lock lock(mutex);

                while (!cancelled) {
                    const auto next = engine.next_timer();
                    call_expired = engine.call_deadline && clock() >= *engine.call_deadline;
                    if (call_expired) {
                        break;
                    }

                    lost = observed_loss != loss_epoch.load() || lifecycle_lost;
                    if (lost) {
                        observed_loss = loss_epoch.load();
                        break;
                    }

                    const auto session = std::find_if(queue.begin(), queue.end(), [](const Task& queued) {
                        return queued.kind == Kind::Session;
                    });
                    if (session != queue.end()) {
                        task = std::move(*session);
                        queue.erase(session);
                        queued_bytes -= task->bytes;
                        break;
                    }

                    if (next && next->first <= clock() && (queue.empty() || !last_timer)) {
                        timer = next->second;
                        break;
                    }

                    if (!queue.empty()) {
                        task = std::move(queue.front());
                        queue.pop_front();
                        queued_bytes -= task->bytes;
                        break;
                    }

                    if (next || engine.call_deadline) {
                        auto wake = engine.call_deadline.value_or(Clock::time_point::max());
                        if (next) {
                            wake = std::min(wake, next->first);
                        }

                        ready.wait_for(lock, wake - clock());
                    } else {
                        ready.wait(lock);
                    }
                }

                if (cancelled) {
                    if (task) {
                        task->cancel_before_execution();
                    }
                    break;
                }

                status.executing = true;
            }

            if (task && task->kind == Kind::Call) {
                engine.call_completion = std::move(task->call_completion);
            }

            engine.deadline = Clock::now() + limits.turn_time;
            Result result;

            try {
                if (call_expired) {
                    result = unexpected("JavaScript call timeout exceeded.");
                } else if (lifecycle_lost) {
                    result = unexpected("Session lifecycle observations were lost; JavaScript stopped to prevent stale asynchronous work.");
                } else if (cancelled) {
                    result = unexpected("JavaScript execution cancelled.");
                } else if (lost) {
                    result = engine.loss();
                } else if (timer) {
                    result = engine.fire(*timer);
                } else if (task->kind == Kind::Call) {
                    result = engine.evaluate_call(*task);
                } else if (task->kind == Kind::Load) {
                    result = engine.load(*task);
                } else if (task->kind == Kind::Packet) {
                    result = engine.packet(*task);
                } else if (task->kind == Kind::Session) {
                    result = engine.session(task->session);
                }

                if (result) {
                    result = engine.finish_call_if_ready();
                }
            } catch (const std::exception& failure) {
                result = unexpected("JavaScript host failure: " + string(failure.what()));
            }

            last_timer = timer.has_value();
            if (!result) {
                engine.fail_call(result.error());
                message(true, result.error());
                stop();
            }

            {
                lock_guard lock(mutex);
                status.executing = false;
                status.pending_timers = engine.timers.size();
                status.loaded_source_files = engine.modules.file_count();
                status.loaded_source_bytes = engine.modules.byte_count();
                if (result && task && (task->kind == Kind::Load || task->kind == Kind::Call) && !cancelled) {
                    status.accepting_events = true;
                }
                if (result && task && task->kind == Kind::Packet) {
                    ++status.processed_packets;
                }
            }

            if (task && task->turn_completion) {
                task->turn_completion->set_value(std::move(result));
            }
        }
    } catch (const std::exception& failure) {
        if (!announced) {
            startup.set_value(unexpected(failure.what()));
        } else {
            message(true, "JavaScript host failure: " + string(failure.what()));
        }
        stop();
    }

    lock_guard lock(mutex);
    status.executing = false;
    status.stopped = true;
    status.pending_timers = 0;
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::State::submit_with_result(Task task) {
    auto future = task.turn_completion.emplace().get_future();
    submit(task);

    return future;
}

void JavaScriptRuntime::State::submit(Task& task) {
    lock_guard lock(mutex);
    const bool loads_script = task.kind == Kind::Load || task.kind == Kind::Call;
    const char* error = nullptr;

    if (!started || cancelled) {
        error = "JavaScript runtime is not running.";
    } else if (loads_script && load_requested) {
        error = "A runtime accepts one script. Create a new runtime to replace it.";
    } else if (loads_script &&
        (task.source.size() > limits.source_bytes ||
            task.filename.size() > 1024 ||
            task.filename.find('\0') != string::npos)) {
        error = "JavaScript source or filename exceeds the input limits.";
    } else if (queue.size() >= limits.queued_tasks || task.bytes > limits.queued_bytes - queued_bytes) {
        error = "JavaScript task queue is full.";
    }

    if (error) {
        task.reject(error);
        return;
    }

    const auto submitted_bytes = task.bytes;
    queue.push_back(std::move(task));
    queued_bytes += submitted_bytes;
    if (loads_script) {
        load_requested = true;
    }

    ready.notify_one();
}

bool JavaScriptRuntime::State::publish(const PlayPacketEvent& event) {
    lock_guard lock(mutex);
    size_t bytes = sizeof(Task);

    const auto account = [&](size_t length) {
        if (length > limits.queued_bytes - std::min(bytes, limits.queued_bytes)) {
            return false;
        }

        bytes += length;
        return true;
    };

    if (
        !status.accepting_events ||
        cancelled ||
        event.original.payload.size() > limits.packet_bytes ||
        queue.size() >= limits.queued_tasks ||
        !account(event.session_id.size()) ||
        !account(event.original.payload.size()) ||
        !account(event.original.name ? event.original.name->size() : 0) ||
        (event.delivery && !account(event.delivery->error.size())) ||
        (event.interception &&
            (!account(event.interception->action.size()) ||
                (event.interception->replacement && !account(event.interception->replacement->payload.size())))) ||
        bytes > limits.queued_bytes - queued_bytes
    ) {
        ++status.dropped_packets;
        if (status.accepting_events && !cancelled) {
            notify_loss(false);
        }
        return false;
    }

    if (event.dropped_events_before) {
        notify_loss(false);
    }

    try {
        Task task;
        task.kind = Kind::Packet;
        task.event = event;
        task.event.entities.reset();
        task.loss_epoch = loss_epoch.load();
        if (event.original.name) {
            task.name = string(*event.original.name);
        }

        task.event.original.name.reset();
        task.bytes = bytes;
        queue.push_back(std::move(task));
    } catch (const std::exception&) {
        ++status.dropped_packets;
        notify_loss(false);
        return false;
    }

    queued_bytes += bytes;
    ready.notify_one();
    return true;
}

bool JavaScriptRuntime::State::publish_session(const PlayPacketSessionEvent& event) {
    lock_guard lock(mutex);

    if (!status.accepting_events || cancelled) {
        return false;
    }

    const auto bytes = sizeof(Task) + event.session_id.size();
    if (queue.size() >= limits.queued_tasks || bytes > limits.queued_bytes - queued_bytes) {
        notify_loss(true);
        return false;
    }

    try {
        Task task;
        task.kind = Kind::Session;
        task.session = event;
        task.bytes = bytes;
        queue.push_back(std::move(task));
    } catch (...) {
        notify_loss(true);
        return false;
    }

    queued_bytes += bytes;
    ready.notify_one();
    return true;
}

void JavaScriptRuntime::State::notify_loss(bool lifecycle) {
    if (cancelled) {
        return;
    }

    ++loss_epoch;
    if (lifecycle) {
        lifecycle_lost = true;
    }

    ready.notify_one();
}

void JavaScriptRuntime::State::stop() {
    cancelled = true;
    {
        lock_guard lock(mutex);
        status.accepting_events = false;
        for (auto& task : queue) {
            if (task.kind == Kind::Packet) {
                ++status.dropped_packets;
            } else {
                task.cancel_before_execution();
            }
        }

        queue.clear();
        queued_bytes = 0;
    }

    ready.notify_all();
}

void JavaScriptRuntime::State::message(bool error, string text) {
    text.resize(std::min(text.size(), limits.message_bytes));

    lock_guard lock(mutex);
    if (messages.size() == limits.messages) {
        ++status.dropped_messages;
        if (!error) {
            return;
        }
        messages.pop_front();
    }

    messages.push_back({error, std::move(text)});
}

}
