// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketValidation.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct EntitySpatialBatch;

enum class PlayPacketOrigin { Synthetic, Received, Injected };

struct PlayPacketSessionEvent {
    std::string session_id;
    PacketContext context;
    std::uint64_t protocol_generation = 0;
    bool closed = false;
};

struct PlayPacketObservation {
    PacketContext context;
    std::int32_t identifier;
    std::optional<std::string_view> name;
    std::vector<std::byte> payload;
};

struct PlayPacketDelivery {
    std::uint64_t send_sequence;
    bool written;
    std::string error;
    std::optional<std::uint64_t> held_sequence = {};
};

struct PlayPacketInterception {
    std::uint64_t held_sequence;
    std::string action;
    std::size_t buffered_frames;
    std::size_t buffered_bytes;
    std::optional<MinecraftPacket> replacement = {};
};

struct PlayPacketEvent {
    std::string session_id;
    bool injected = false;
    std::optional<std::uint64_t> replay_of;
    std::optional<std::uint64_t> draft_id;
    std::optional<PlayPacketDelivery> delivery;
    std::optional<PlayPacketInterception> interception;

    std::uint64_t sequence = 0;
    std::int64_t timestamp_unix_us = 0;
    std::int64_t elapsed_us = 0;
    std::uint64_t dropped_events_before = 0;

    PlayPacketObservation original{};
    std::optional<PacketValidationError> decode_error;
    PlayPacketOrigin origin = PlayPacketOrigin::Synthetic;
    std::optional<std::uint64_t> protocol_generation;
    std::shared_ptr<const EntitySpatialBatch> entities;
    std::chrono::steady_clock::time_point received_at{};
};

}
