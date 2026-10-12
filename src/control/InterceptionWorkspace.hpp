#pragma once

#include "control/PacketHistory.hpp"
#include <expected>
#include <functional>
#include <string_view>

namespace m1tmc {

enum class InterceptionAction {
    Arm,
    Forward,
    Drop,
    Disable,
    Edit,
    EditField,
    Reset
};

struct InterceptionCommand {
    InterceptionAction action;
    PacketDirection direction = PacketDirection::ClientToServer;
    std::int32_t identifier = 0;
    std::uint64_t sequence = 0;
    std::uint64_t timeout_ms = 5000;
    std::vector<std::byte> payload = {};
    std::string expression = {};
};

std::expected<InterceptionCommand, std::string> parse_interception_rule(std::string_view text);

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
    std::function<std::string(std::uint64_t, const InterceptionCommand&)> command;
};

}
