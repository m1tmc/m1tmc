#pragma once

#include "protocol/play/PlayPacketObservation.hpp"
#include "protocol/PacketValidation.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace m1tmc {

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
};

}
