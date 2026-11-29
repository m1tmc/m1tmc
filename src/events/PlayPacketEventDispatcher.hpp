// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace m1tmc {

struct PlayPacketDispatchProgress {
    std::uint64_t accepted = 0;
    std::uint64_t completed = 0;
    std::uint64_t last_sequence = 0;
    std::size_t queued_events = 0;
    std::size_t queued_bytes = 0;
};

class PlayPacketEventDispatcher {
public:
    using Sink = std::function<void(const PlayPacketEvent&)>;
    using OutputPoll = std::function<void(std::size_t)>;
    using SessionSink = std::function<bool(const PlayPacketSessionEvent&)>;
    using LossSink = std::function<void(bool)>;

    explicit PlayPacketEventDispatcher(Sink sink, std::size_t maximum_events = DEFAULT_MAXIMUM_EVENTS, std::size_t maximum_bytes = DEFAULT_MAXIMUM_BYTES, OutputPoll poll = {}, SessionSink session_sink = {}, LossSink loss_sink = {}, std::chrono::milliseconds poll_interval = std::chrono::milliseconds{200});
    PlayPacketEventDispatcher(Sink sink, OutputPoll poll, SessionSink session_sink = {}, LossSink loss_sink = {}, std::chrono::milliseconds poll_interval = std::chrono::milliseconds{200});
    ~PlayPacketEventDispatcher();

    bool publish(PlayPacketEvent event);
    bool publish_session(PlayPacketSessionEvent event);
    void close();

    std::uint64_t dropped_events() const;
    std::uint64_t sink_failures() const;
    PlayPacketDispatchProgress progress() const;
    std::size_t pending_chunks() const {
        return queued_chunks.load();
    }

private:
    static constexpr std::size_t DEFAULT_MAXIMUM_EVENTS = 1024;
    static constexpr std::size_t DEFAULT_MAXIMUM_BYTES = 8 * 1024 * 1024;

    struct QueuedEvent {
        PlayPacketEvent event;
        std::size_t bytes;
        bool chunk;
    };

    void run();
    void report_loss(bool lifecycle);

    Sink sink;
    OutputPoll poll;
    std::chrono::milliseconds poll_interval;
    SessionSink session_sink;
    LossSink loss_sink;
    std::size_t maximum_events;
    std::size_t maximum_bytes;

    std::size_t queued_bytes = 0;
    std::uint64_t pending_drops = 0;

    std::atomic<std::uint64_t> dropped_count{0};
    std::atomic<std::size_t> queued_chunks{0};
    std::atomic<std::uint64_t> failure_count{0};
    std::atomic<std::uint64_t> accepted_count{0};
    std::atomic<std::uint64_t> completed_count{0};
    std::atomic<std::uint64_t> last_sequence{0};

    bool stopping = false;
    mutable std::mutex queue_mutex;
    std::mutex close_mutex;
    std::condition_variable ready;
    std::deque<QueuedEvent> queue;
    std::thread worker;
};

}
