#include "protocol/login/LoginPacketDecoder.hpp"

#include "codec/PacketReader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

namespace m1tmc {

using std::array;
using std::byte;
using std::copy;
using std::expected;
using std::int32_t;
using std::move;
using std::size_t;
using std::span;
using std::unexpected;

namespace {

constexpr int32_t LOGIN_START_PACKET_IDENTIFIER = 0x00;
constexpr int32_t ENCRYPTION_PACKET_IDENTIFIER = 0x01;
constexpr int32_t SET_COMPRESSION_PACKET_IDENTIFIER = 0x03;
constexpr size_t PLAYER_UUID_BYTE_COUNT = 16;
constexpr size_t MAXIMUM_USERNAME_BYTE_COUNT = 64;
constexpr size_t MAXIMUM_SERVER_IDENTIFIER_BYTE_COUNT = 80;
constexpr size_t MAXIMUM_PUBLIC_KEY_BYTE_COUNT = 4 * 1024;
constexpr size_t MAXIMUM_VERIFY_TOKEN_BYTE_COUNT = 4 * 1024;
constexpr size_t MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT = 4 * 1024;

}

expected<int32_t, LoginPacketDecodeError> decode_login_packet_identifier(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    return *packet_identifier;
}

expected<LoginStartPacket, LoginPacketDecodeError> decode_login_start_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != LOGIN_START_PACKET_IDENTIFIER) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }

    auto username = packet_reader.read_string(MAXIMUM_USERNAME_BYTE_COUNT);
    auto player_uuid_bytes = packet_reader.read_bytes(PLAYER_UUID_BYTE_COUNT);

    if (!username || !player_uuid_bytes) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    array<byte, PLAYER_UUID_BYTE_COUNT> player_uuid{};
    copy(player_uuid_bytes->begin(), player_uuid_bytes->end(), player_uuid.begin());

    return LoginStartPacket{move(*username), player_uuid};
}

expected<EncryptionRequestPacket, LoginPacketDecodeError> decode_encryption_request_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != ENCRYPTION_PACKET_IDENTIFIER) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }

    auto server_identifier = packet_reader.read_string(MAXIMUM_SERVER_IDENTIFIER_BYTE_COUNT);
    auto public_key = packet_reader.read_byte_array(MAXIMUM_PUBLIC_KEY_BYTE_COUNT);
    auto verify_token = packet_reader.read_byte_array(MAXIMUM_VERIFY_TOKEN_BYTE_COUNT);
    const auto should_authenticate = packet_reader.read_boolean();

    if (!server_identifier || !public_key || !verify_token || !should_authenticate) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return EncryptionRequestPacket{move(*server_identifier), move(*public_key), move(*verify_token), *should_authenticate};
}

expected<EncryptionResponsePacket, LoginPacketDecodeError> decode_encryption_response_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != ENCRYPTION_PACKET_IDENTIFIER) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }

    auto encrypted_shared_secret = packet_reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);
    auto encrypted_verify_token = packet_reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);

    if (!encrypted_shared_secret || !encrypted_verify_token) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return EncryptionResponsePacket{move(*encrypted_shared_secret), move(*encrypted_verify_token)};
}

expected<SetCompressionPacket, LoginPacketDecodeError> decode_set_compression_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != SET_COMPRESSION_PACKET_IDENTIFIER) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }

    const auto threshold = packet_reader.read_varint();

    if (!threshold) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return SetCompressionPacket{*threshold};
}

}
