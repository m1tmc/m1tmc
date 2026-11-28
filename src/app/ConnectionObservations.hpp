// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "app/ProxyOptions.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "research/WorldActivity.hpp"
#include "research/WorldTracker.hpp"

#include <boost/asio/io_context.hpp>

namespace m1tmc {

class ConnectionObservations {
public:
    struct Outputs {
        PlayLogMode log = PlayLogMode::None;
        std::shared_ptr<PlayPacketCaptureWriter> capture;
        PlayPacketEventDispatcher::Sink packets;
        PlayPacketEventDispatcher::SessionSink sessions;
        PlayPacketEventDispatcher::LossSink loss;
        std::function<void()> poll;
        std::function<void(const WorldBlockObservation&)> entity_release = {};
    };

    ConnectionObservations(boost::asio::io_context& context, Outputs outputs);
    ~ConnectionObservations();
    ConnectionObservations(const ConnectionObservations&) = delete;
    ConnectionObservations& operator=(const ConnectionObservations&) = delete;

    void set_block_observer(std::function<void(const WorldBlockObservation&)> observer);
    void stop();
    bool running() const;
    std::shared_ptr<PlayPacketEventDispatcher> dispatcher() const { return events; }

    std::shared_ptr<const WorldSnapshot> world_snapshot(const std::string& session) const;
    std::shared_ptr<const WorldActivitySnapshot> activity_snapshot(const std::string& session, std::uint64_t generation) const;
    WorldActivity& activity() const { return *retained; }

    std::uint64_t dropped_events() const;
    std::uint64_t sink_failures() const;
    std::size_t pending_chunks() const;
    PlayPacketDispatchProgress progress() const;

private:
    struct Delivery;
    std::shared_ptr<Delivery> delivery;
    std::shared_ptr<WorldActivity> retained;
    std::shared_ptr<WorldTracker> world;
    std::shared_ptr<PlayPacketEventDispatcher> events;
    PlayPacketDispatchProgress stopped_progress;
    std::uint64_t stopped_drops = 0;
    std::uint64_t stopped_failures = 0;
};

}
