#pragma once

#include "control/PacketInjection.hpp"

#include <chrono>
#include <atomic>
#include <memory>
#include <cstddef>
#include <functional>

namespace m1tmc {

inline constexpr std::uint64_t MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS = 100;
inline constexpr std::uint64_t MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS = 10000;

using ReplacementPermission = std::shared_ptr<std::atomic<bool>>;
using ReplacementCompletion = std::function<void(std::expected<std::uint64_t, std::string>)>;

struct PacketReplacementResult {
    std::vector<std::byte> frame;
    std::optional<std::expected<std::uint64_t, std::string>> completion;
    std::optional<MinecraftPacket> replacement;
};

class PacketReplacement {
public:
    using Clock = std::chrono::steady_clock;
    std::expected<void, std::string> arm(const MinecraftPacket& packet, const PacketContext& context, std::uint64_t timeout_ms, Clock::time_point now, ReplacementPermission permission = {});
    PacketReplacementResult offer(const MinecraftPacket& outgoing, const PacketContext& context, std::uint64_t sequence, std::vector<std::byte> frame, std::optional<std::int32_t> compression, Clock::time_point now);
    bool active() const;
    Clock::time_point deadline() const;
    void cancel();

private:
    static constexpr std::size_t MAXIMUM_PAYLOAD_BYTES = 4 * 1024;
    std::optional<MinecraftPacket> replacement_packet;
    PacketContext selected_context{};
    ReplacementPermission permission;
    Clock::time_point replacement_deadline;
};

}
