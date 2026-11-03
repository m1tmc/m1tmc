// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExecutionPermission.hpp"
#include "control/PacketInjection.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

namespace m1tmc {

inline constexpr std::uint64_t MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS = 100;
inline constexpr std::uint64_t MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS = 10000;

inline constexpr std::size_t MAXIMUM_INTERCEPTION_RULES = 4;

struct PacketReplacementSnapshot {
    std::uint64_t id = 0;
    std::uint64_t session = 0;
    std::uint64_t protocol_generation = 0;
    std::string name;
    PacketContext context{};
    std::int32_t identifier = 0;
    bool continuous = false;
    bool active = false;
    std::size_t accepted = 0;
    std::uint64_t accepted_sequence = 0;
    bool failed = false;
    std::string decision;
    std::string message;
    std::int64_t remaining_ms = 0;
    ExecutionPermission permission;
};

using ReplacementCompletion = std::function<void(std::expected<std::uint64_t, std::string>)>;

struct PacketReplacementRule {
    std::string input;
    nlohmann::json condition = true;
    std::string decision = "pass";
    bool continuous = false;
    bool reads_packet = false;
    std::vector<PacketFieldAssignment> edits;
    std::optional<nlohmann::json> payload;
};

std::expected<PacketReplacementRule, std::string> parse_packet_replacement_rule(const nlohmann::json& value);

struct PacketReplacementRequest {
    MinecraftPacket packet;
    std::optional<PacketReplacementRule> rule;
    PacketReplacementRequest(MinecraftPacket packet) : packet(std::move(packet)) {}
    PacketReplacementRequest(std::int32_t identifier, std::vector<std::byte> payload) : packet{identifier, std::move(payload)} {}
};

struct PacketReplacementResult {
    std::vector<std::byte> frame;
    std::optional<std::expected<std::uint64_t, std::string>> completion;
    std::optional<MinecraftPacket> replacement;
    std::string decision;
    bool selected = false;
};

class PacketReplacement {
public:
    using Clock = std::chrono::steady_clock;
    std::expected<void, std::string> arm(const PacketReplacementRequest& request, const PacketContext& context, std::uint64_t timeout_ms, Clock::time_point now,
        ExecutionPermission permission = {});
    PacketReplacementResult offer(const MinecraftPacket& outgoing, const PacketContext& context, std::uint64_t sequence, std::vector<std::byte> frame,
        std::optional<std::int32_t> compression, Clock::time_point now, const PlayPacketEvent* event = nullptr);
    bool active() const;
    bool permission_revoked() const;
    Clock::time_point deadline() const;
    void cancel();

private:
    static constexpr std::size_t MAXIMUM_PAYLOAD_BYTES = 4 * 1024;
    std::optional<PacketReplacementRequest> request;
    PacketContext selected_context{};
    ExecutionPermission permission;
    Clock::time_point replacement_deadline;
};

}
