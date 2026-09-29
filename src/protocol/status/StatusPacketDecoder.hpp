#pragma once

#include "protocol/status/StatusPacketDecodeError.hpp"
#include "protocol/status/StatusPacketType.hpp"
#include "protocol/status/StatusPingPacket.hpp"
#include "protocol/status/StatusResponsePacket.hpp"

#include <cstddef>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<StatusPacketType, StatusPacketDecodeError> decode_status_packet_type(std::span<const std::byte> packet_data);
std::expected<void, StatusPacketDecodeError> decode_status_request_packet(std::span<const std::byte> packet_data);
std::expected<StatusResponsePacket, StatusPacketDecodeError> decode_status_response_packet(std::span<const std::byte> packet_data);
std::expected<StatusPingPacket, StatusPacketDecodeError> decode_status_ping_packet(std::span<const std::byte> packet_data);

}
