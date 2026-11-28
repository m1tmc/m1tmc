// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketHistory.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::uint64_t MINIMUM_INTERCEPTION_TIMEOUT_MS = 100;
inline constexpr std::uint64_t MAXIMUM_INTERCEPTION_TIMEOUT_MS = 30000;
inline constexpr std::uint64_t DEFAULT_INTERCEPTION_TIMEOUT_MS = 5000;

enum class InterceptionHoldMode { Timed, UntilReleased };

enum class InterceptionPolicy { PreserveOrder, SelectedOnly };

enum class InterceptionStep {
    Pass,
    Held,
    Buffered,
    TimeoutForward,
    OverflowForward
};

struct InterceptionResult {
    InterceptionStep step;
    std::vector<std::byte> output;
};

class PacketInterception {
public:
    using Clock = std::chrono::steady_clock;

    explicit PacketInterception(std::size_t maximum_frames = 4096, std::size_t maximum_bytes = 1024 * 1024);

    std::expected<void, std::string> arm(PacketDirection direction, std::int32_t identifier, std::optional<std::chrono::milliseconds> timeout, InterceptionPolicy policy = InterceptionPolicy::PreserveOrder);
    InterceptionResult offer(const MinecraftPacket& packet, const PacketContext& context, std::uint64_t sequence, std::vector<std::byte> frame, Clock::time_point now);
    std::expected<std::vector<std::byte>, std::string> release(std::uint64_t sequence, bool drop);
    std::expected<std::vector<std::byte>, std::string> forward(std::uint64_t sequence, std::optional<std::int32_t> compression_threshold);
    std::vector<std::byte> disable();
    void clear();

    std::expected<void, std::string> edit(std::uint64_t sequence, const std::vector<std::byte>& payload);
    std::expected<void, std::string> edit_field(std::uint64_t sequence, std::string_view expression);
    std::expected<void, std::string> reset(std::uint64_t sequence);

    bool armed() const;
    PacketDirection direction() const;
    std::int32_t identifier() const;
    InterceptionHoldMode hold_mode() const;
    InterceptionPolicy policy() const;
    bool blocks(PacketDirection direction) const;

    const std::optional<PacketHistoryEntry>& head() const;
    const std::optional<MinecraftPacket>& edited() const;
    std::uint64_t revision() const;
    std::optional<Clock::time_point> deadline() const;
    bool expired(Clock::time_point now) const;

    std::size_t frame_limit() const;
    std::size_t byte_limit() const;
    std::size_t queued_frames() const;
    std::size_t queued_bytes() const;

private:
    static constexpr std::size_t MAXIMUM_PAYLOAD_BYTES = 64 * 1024;

    bool matches_held_sequence(std::uint64_t sequence) const;
    std::vector<std::byte> drain(bool drop);

    InterceptionPolicy selected_policy = InterceptionPolicy::PreserveOrder;
    bool rule_armed = false;
    PacketDirection selected_direction = PacketDirection::ClientToServer;
    std::int32_t selected_identifier = 0;
    std::optional<std::chrono::milliseconds> timeout{std::chrono::milliseconds(DEFAULT_INTERCEPTION_TIMEOUT_MS)};

    std::optional<PacketHistoryEntry> held_packet;
    std::optional<MinecraftPacket> edited_packet;
    std::uint64_t edit_revision = 0;
    std::optional<Clock::time_point> expires;
    std::deque<std::vector<std::byte>> held_frames;
    std::size_t buffered_bytes = 0;

    std::size_t maximum_frames;
    std::size_t maximum_bytes;
};

}
