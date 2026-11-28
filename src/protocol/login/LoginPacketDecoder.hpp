// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace m1tmc {

enum class LoginPacketDecodeError {
    UnexpectedPacketIdentifier,
    InvalidPacketData,
    TrailingPacketData,
    UnsupportedPacketContext
};

struct LoginStartPacket {
    std::string username;
    std::optional<std::array<std::byte, 16>> player_uuid;
};

struct EncryptionRequestPacket {
    std::string server_identifier;
    std::vector<std::byte> public_key;
    std::vector<std::byte> verify_token;
    bool should_authenticate;
};

struct EncryptionResponsePacket {
    std::vector<std::byte> encrypted_shared_secret;
    std::vector<std::byte> encrypted_verify_token;
};

struct SetCompressionPacket {
    std::int32_t threshold;
};

struct LoginSuccessPacket {
    std::string username;
    std::array<std::byte, 16> player_uuid;
};

std::expected<std::int32_t, LoginPacketDecodeError> decode_login_packet_identifier(std::span<const std::byte> packet_data);
std::expected<LoginStartPacket, LoginPacketDecodeError> decode_login_start_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<EncryptionRequestPacket, LoginPacketDecodeError> decode_encryption_request_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<EncryptionResponsePacket, LoginPacketDecodeError> decode_encryption_response_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<SetCompressionPacket, LoginPacketDecodeError> decode_set_compression_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<LoginSuccessPacket, LoginPacketDecodeError> decode_login_success_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<void, LoginPacketDecodeError> decode_login_acknowledged_packet(std::span<const std::byte> packet_data, const PacketContext& context);

}
