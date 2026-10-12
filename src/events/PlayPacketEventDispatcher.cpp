#include "events/PlayPacketEventDispatcher.hpp"

#include <stdexcept>
#include <utility>

namespace m1tmc {

using std::invalid_argument;
using std::lock_guard;
using std::move;
using std::size_t;
using std::thread;
using std::uint64_t;
using std::unique_lock;

namespace {

size_t event_storage_size(const PlayPacketEvent& event) {
    size_t bytes = sizeof(PlayPacketEvent) + event.session_id.capacity() + event.original.payload.capacity();
    if (event.delivery) {
        bytes += event.delivery->error.capacity();
    }
    if (event.interception) {
        bytes += event.interception->action.capacity();
        if (event.interception->replacement) {
            bytes += event.interception->replacement->payload.capacity();
        }
    }
    if (event.transform) {
        if (event.transform->packet) {
            bytes += event.transform->packet->payload.capacity();
        }
        bytes += event.transform->applied_rules.capacity() * sizeof(PlayPacketTransformRecord);
        for (const auto& rule : event.transform->applied_rules) {
            bytes += rule.rule_name.capacity();
        }
    }
    return bytes;
}

}

PlayPacketEventDispatcher::PlayPacketEventDispatcher(Sink sink, size_t maximum_events, size_t maximum_bytes) : sink(move(sink)), maximum_events(maximum_events), maximum_bytes(maximum_bytes) {
    if (!this->sink || maximum_events == 0 || maximum_bytes == 0) {
        throw invalid_argument("Event dispatcher requires a sink and positive queue limits");
    }
    worker = thread([this] { run(); });
}

PlayPacketEventDispatcher::~PlayPacketEventDispatcher() {
    close();
}

bool PlayPacketEventDispatcher::publish(PlayPacketEvent event) {
    const size_t bytes = event_storage_size(event);
    {
        lock_guard lock(queue_mutex);
        if (stopping || queue.size() >= maximum_events || bytes > maximum_bytes - queued_bytes) {
            ++pending_drops;
            ++dropped_count;
            return false;
        }
        event.dropped_events_before = pending_drops;
        queue.push_back(QueuedEvent{move(event), bytes});
        queued_bytes += bytes;
        pending_drops = 0;
    }
    ready.notify_one();
    return true;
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

void PlayPacketEventDispatcher::run() {
    while (true) {
        QueuedEvent item;
        {
            unique_lock lock(queue_mutex);
            ready.wait(lock, [this] { return stopping || !queue.empty(); });
            if (queue.empty()) {
                return;
            }
            item = move(queue.front());
            queue.pop_front();
            queued_bytes -= item.bytes;
        }
        try {
            sink(item.event);
        } catch (...) {
            ++failure_count;
        }
    }
}

}
