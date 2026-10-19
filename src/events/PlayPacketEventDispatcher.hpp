#pragma once

#include "events/PlayPacketEvent.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace m1tmc {

class PlayPacketEventDispatcher {
public:
    using Sink = std::function<void(const PlayPacketEvent&)>;
    using OutputPoll = std::function<void()>;

    explicit PlayPacketEventDispatcher(Sink sink, std::size_t maximum_events = 1024, std::size_t maximum_bytes = 8 * 1024 * 1024, OutputPoll poll = {});
    PlayPacketEventDispatcher(Sink sink, OutputPoll poll);
    ~PlayPacketEventDispatcher();
    bool publish(PlayPacketEvent event);
    void close();
    std::uint64_t dropped_events() const;
    std::uint64_t sink_failures() const;

private:
    struct QueuedEvent {
        PlayPacketEvent event;
        std::size_t bytes;
    };

    void run();

    Sink sink;
    OutputPoll poll;
    std::size_t maximum_events;
    std::size_t maximum_bytes;
    std::size_t queued_bytes = 0;
    std::uint64_t pending_drops = 0;
    std::atomic<std::uint64_t> dropped_count{0};
    std::atomic<std::uint64_t> failure_count{0};
    bool stopping = false;
    std::mutex queue_mutex;
    std::mutex close_mutex;
    std::condition_variable ready;
    std::deque<QueuedEvent> queue;
    std::thread worker;
};

}
