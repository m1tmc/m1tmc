#pragma once

#include "protocol/login/EncryptionRequestPacket.hpp"
#include "protocol/login/EncryptionResponsePacket.hpp"
#include "protocol/login/LoginPacketDecodeError.hpp"
#include "protocol/login/LoginStartPacket.hpp"
#include "protocol/login/SetCompressionPacket.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<std::int32_t, LoginPacketDecodeError> decode_login_packet_identifier(std::span<const std::byte> packet_data);
std::expected<LoginStartPacket, LoginPacketDecodeError> decode_login_start_packet(std::span<const std::byte> packet_data);
std::expected<EncryptionRequestPacket, LoginPacketDecodeError> decode_encryption_request_packet(std::span<const std::byte> packet_data);
std::expected<EncryptionResponsePacket, LoginPacketDecodeError> decode_encryption_response_packet(std::span<const std::byte> packet_data);
std::expected<SetCompressionPacket, LoginPacketDecodeError> decode_set_compression_packet(std::span<const std::byte> packet_data);
}
