// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace m1tmc {

enum class StatusPacketDecodeError { UnexpectedPacketIdentifier, InvalidPacketData, TrailingPacketData };

enum class StatusPacketType { StatusInformation, Ping };

struct StatusResponsePacket {
    std::string response_json;
};

struct StatusPingPacket {
    std::int64_t payload;
};

inline constexpr std::size_t MAXIMUM_STATUS_RESPONSE_BYTE_COUNT = 131'068;
inline constexpr std::int32_t STATUS_INFORMATION_PACKET_IDENTIFIER = 0x00;
inline constexpr std::int32_t STATUS_PING_PACKET_IDENTIFIER = 0x01;

std::expected<StatusPacketType, StatusPacketDecodeError> decode_status_packet_type(std::span<const std::byte> packet_data);
std::expected<void, StatusPacketDecodeError> decode_status_request_packet(std::span<const std::byte> packet_data);
std::expected<StatusResponsePacket, StatusPacketDecodeError> decode_status_response_packet(std::span<const std::byte> packet_data);
std::expected<StatusPingPacket, StatusPacketDecodeError> decode_status_ping_packet(std::span<const std::byte> packet_data);

}
