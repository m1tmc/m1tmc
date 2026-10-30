// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <chrono>

namespace m1tmc {

class PlayPacketEventSource {
public:
    PlayPacketEventSource();
    PlayPacketEventSource(const PlayPacketEventSource&) = delete;
    PlayPacketEventSource& operator=(const PlayPacketEventSource&) = delete;
    const std::string& identity() const { return session_id; }
    PlayPacketEvent make_event(MinecraftPacket packet, const PacketContext& context);
    PlayPacketEvent make_received_event(MinecraftPacket packet, const PacketContext& context);
    PlayPacketEvent make_injected_event(MinecraftPacket packet, const PacketContext& context);

    PlayPacketEvent make_delivery_event(std::uint64_t send_sequence, const PacketContext& context, std::int32_t identifier, bool written, std::string error,
        std::optional<std::uint64_t> held_sequence = std::nullopt);

    PlayPacketEvent make_interception_event(
        const PacketContext& context, std::int32_t identifier, std::uint64_t held_sequence, std::string action, std::size_t frames, std::size_t bytes);

private:
    PlayPacketEvent make_base_event();
    std::string session_id;
    std::uint64_t next_sequence = 1;
    std::chrono::steady_clock::time_point started_at;
};

}
