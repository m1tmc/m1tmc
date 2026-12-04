// SPDX-License-Identifier: MPL-2.0

#include "events/PlayPacketEventDispatcher.hpp"

#include "research/EntityTracker.hpp"

#include <chrono>
#include <optional>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using std::invalid_argument;
using std::lock_guard;
using std::size_t;
using std::thread;
using std::uint64_t;
using std::unique_lock;

namespace {

size_t event_storage_size(const PlayPacketEvent& event) {
    size_t bytes = sizeof(PlayPacketEvent) + event.session_id.capacity() + event.original.payload.capacity();

    if (event.entities) {
        bytes += sizeof(EntitySpatialBatch) + event.entities->dimension.capacity();
        bytes += event.entities->changes.capacity() * sizeof(EntitySpatialObservation);
        bytes += event.entities->activity.capacity() * sizeof(EntityActivityObservation);

        for (const auto& change : event.entities->changes) {
            if (change.position) {
                bytes += change.position->packet_name.capacity();
            }
        }

        for (const auto& observation : event.entities->activity) {
            bytes += observation.kind.capacity() + observation.dimension.capacity();

            if (!observation.action_details.is_null()) {
                bytes += 4096;
            }

            if (observation.position) {
                bytes += observation.position->packet_name.capacity();
            }
        }
    }

    if (event.delivery) {
        bytes += event.delivery->error.capacity();
    }

    if (event.interception) {
        bytes += event.interception->action.capacity();

        if (event.interception->replacement) {
            bytes += event.interception->replacement->payload.capacity();
        }
    }

    return bytes;
}

}

PlayPacketEventDispatcher::PlayPacketEventDispatcher(Sink sink, size_t maximum_events, size_t maximum_bytes, OutputPoll poll, SessionSink session_sink, LossSink loss_sink, std::chrono::milliseconds poll_interval)
    : sink(std::move(sink)),
      poll(std::move(poll)),
      poll_interval(poll_interval),
      session_sink(std::move(session_sink)),
      loss_sink(std::move(loss_sink)),
      maximum_events(maximum_events),
      maximum_bytes(maximum_bytes) {
    if (!this->sink || maximum_events == 0 || maximum_bytes == 0 || poll_interval.count() <= 0) {
        throw invalid_argument("Event dispatcher requires a sink and positive queue limits");
    }

    worker = thread([this] { run(); });
}

PlayPacketEventDispatcher::PlayPacketEventDispatcher(Sink sink, OutputPoll poll, SessionSink session_sink, LossSink loss_sink, std::chrono::milliseconds poll_interval)
    : PlayPacketEventDispatcher(std::move(sink), DEFAULT_MAXIMUM_EVENTS, DEFAULT_MAXIMUM_BYTES, std::move(poll), std::move(session_sink), std::move(loss_sink), poll_interval) {
}

PlayPacketEventDispatcher::~PlayPacketEventDispatcher() {
    close();
}

bool PlayPacketEventDispatcher::publish(PlayPacketEvent event) {
    const size_t bytes = event_storage_size(event);

    {
        unique_lock lock(queue_mutex);

        if (stopping || queue.size() >= maximum_events || bytes > maximum_bytes - queued_bytes) {
            ++pending_drops;
            ++dropped_count;
            const bool active = !stopping;
            lock.unlock();

            if (active) {
                report_loss(false);
            }

            return false;
        }

        event.dropped_events_before = pending_drops;
        const bool chunk = event.original.context.state == ProtocolState::Play &&
            event.original.context.direction == PacketDirection::ServerToClient &&
            event.original.name &&
            *event.original.name == "map_chunk";

        queue.push_back(QueuedEvent{std::move(event), bytes, chunk});
        ++accepted_count;
        queued_chunks += chunk;
        queued_bytes += bytes;
        pending_drops = 0;
    }

    ready.notify_one();

    return true;
}

bool PlayPacketEventDispatcher::publish_session(PlayPacketSessionEvent event) {
    {
        lock_guard lock(queue_mutex);

        if (stopping) {
            return false;
        }
    }

    if (!session_sink) {
        return true;
    }

    try {
        if (session_sink(event)) {
            return true;
        }
    } catch (...) {
        ++failure_count;
    }

    report_loss(true);
    return false;
}

void PlayPacketEventDispatcher::close() {
    lock_guard close_lock(close_mutex);

    {
        lock_guard lock(queue_mutex);
        stopping = true;
    }

    ready.notify_one();

    if (worker.joinable()) {
        worker.join();
    }
}

uint64_t PlayPacketEventDispatcher::dropped_events() const {
    return dropped_count.load();
}

uint64_t PlayPacketEventDispatcher::sink_failures() const {
    return failure_count.load();
}

PlayPacketDispatchProgress PlayPacketEventDispatcher::progress() const {
    const lock_guard lock(queue_mutex);

    return {
        accepted_count.load(),
        completed_count.load(),
        last_sequence.load(),
        queue.size(),
        queued_bytes
    };
}

void PlayPacketEventDispatcher::run() {
    auto next_poll = std::chrono::steady_clock::now() + poll_interval;

    while (true) {
        std::optional<QueuedEvent> item;

        {
            unique_lock lock(queue_mutex);

            if (poll) {
                ready.wait_until(lock, next_poll, [this] { return stopping || !queue.empty(); });
            } else {
                ready.wait(lock, [this] { return stopping || !queue.empty(); });
            }

            if (queue.empty() && stopping) {
                return;
            }

            if (!queue.empty()) {
                item = std::move(queue.front());
                queue.pop_front();
                queued_bytes -= item->bytes;
            }
        }

        try {
            if (item) {
                sink(item->event);
            }
        } catch (...) {
            ++failure_count;
            report_loss(false);
        }

        if (item) {
            last_sequence = item->event.sequence;
            ++completed_count;
        }

        if (item && item->chunk) {
            --queued_chunks;
        }

        if (poll && std::chrono::steady_clock::now() >= next_poll) {
            try {
                poll(queued_chunks.load());
            } catch (...) {
                ++failure_count;
            }

            next_poll = std::chrono::steady_clock::now() + poll_interval;
        }
    }
}

void PlayPacketEventDispatcher::report_loss(bool lifecycle) {
    if (!loss_sink) {
        return;
    }

    try {
        loss_sink(lifecycle);
    } catch (...) {
        ++failure_count;
    }
}

}
