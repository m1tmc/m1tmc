#pragma once

#include "events/PlayPacketEvent.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"

#include <chrono>

namespace m1tmc {

class PlayPacketEventSource {
public:
    PlayPacketEventSource();
    PlayPacketEventSource(const PlayPacketEventSource&) = delete;
    PlayPacketEventSource& operator=(const PlayPacketEventSource&) = delete;
    PlayPacketEvent make_event(MinecraftPacket packet, const PacketContext& context, const PlayPacketTransformConfig& config, bool transform_enabled);

private:
    std::string session_id;
    std::uint64_t next_sequence = 1;
    std::chrono::steady_clock::time_point started_at;
};

}
