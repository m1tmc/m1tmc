#include "protocol/login/LoginPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/ProtocolVersion.hpp"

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

expected<LoginStartPacket, LoginPacketDecodeError> decode_login_start_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto identifiers = get_login_packet_identifiers(context);
    if (!identifiers || context.direction != PacketDirection::ClientToServer) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != identifiers->start) {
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

expected<EncryptionRequestPacket, LoginPacketDecodeError> decode_encryption_request_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto identifiers = get_login_packet_identifiers(context);
    if (!identifiers || context.direction != PacketDirection::ServerToClient) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != identifiers->encryption_request) {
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

expected<EncryptionResponsePacket, LoginPacketDecodeError> decode_encryption_response_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto identifiers = get_login_packet_identifiers(context);
    if (!identifiers || context.direction != PacketDirection::ClientToServer) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != identifiers->encryption_response) {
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

expected<SetCompressionPacket, LoginPacketDecodeError> decode_set_compression_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto identifiers = get_login_packet_identifiers(context);
    if (!identifiers || context.direction != PacketDirection::ServerToClient) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != identifiers->set_compression) {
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


expected<void, LoginPacketDecodeError> decode_login_acknowledged_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto identifiers = get_login_packet_identifiers(context);
    if (!identifiers || context.direction != PacketDirection::ClientToServer) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader reader(packet_data);
    const auto identifier = reader.read_varint();
    if (!identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }
    if (*identifier != identifiers->acknowledged) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }
    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }
    return {};
}

}
