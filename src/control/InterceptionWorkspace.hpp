#pragma once

#include "control/PacketHistory.hpp"
#include <functional>

namespace m1tmc {

struct InterceptionSnapshot {
    bool ready = false;
    bool armed = false;
    PacketDirection direction = PacketDirection::ClientToServer;
    std::int32_t identifier = 0;
    std::optional<PacketHistoryEntry> held;
    std::optional<MinecraftPacket> edited;
    std::uint64_t edit_revision = 0;
    std::size_t frames = 0;
    std::size_t bytes = 0;
    std::size_t maximum_frames = 0;
    std::size_t maximum_bytes = 0;
    std::int64_t remaining_ms = 0;
    std::optional<PlayPacketInterception> last_decision;
    std::optional<PlayPacketDelivery> last_write;
};

struct InterceptionWorkspaceAccess {
    std::function<InterceptionSnapshot(std::uint64_t)> snapshot;
    std::function<std::string(std::uint64_t, const ConsoleCommand&)> command;
};

}
