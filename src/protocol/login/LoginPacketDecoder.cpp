// SPDX-License-Identifier: MPL-2.0

#include "protocol/login/LoginPacketDecoder.hpp"

#include "codec/Hex.hpp"
#include "codec/PacketReader.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::array;
using std::byte;
using std::copy;
using std::expected;
using std::int32_t;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t PLAYER_UUID_BYTE_COUNT = 16;
constexpr size_t MAXIMUM_USERNAME_BYTE_COUNT = 64;
constexpr size_t MAXIMUM_SERVER_IDENTIFIER_BYTE_COUNT = 80;
constexpr size_t MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT = 4 * 1024;
constexpr size_t MAXIMUM_PROFILE_PROPERTY_COUNT = 1024;
constexpr size_t MAXIMUM_PROFILE_PROPERTY_BYTES = 32767;

const ProtocolDefinition* login_definition(const PacketContext& context, PacketDirection direction) {
    if (context.state != ProtocolState::Login || context.direction != direction) {
        return nullptr;
    }

    return get_protocol_definition(context.protocol_version);
}

expected<void, LoginPacketDecodeError> read_packet_identifier(PacketReader& reader, int32_t expected_identifier) {
    const auto identifier = reader.read_varint();

    if (!identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (*identifier != expected_identifier) {
        return unexpected(LoginPacketDecodeError::UnexpectedPacketIdentifier);
    }

    return {};
}

expected<vector<byte>, PacketReaderError> read_encrypted_bytes(PacketReader& reader, bool short_length) {
    if (!short_length) {
        return reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);
    }

    const auto length = reader.read_unsigned_short();

    if (!length) {
        return unexpected(length.error());
    }

    if (*length > MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT) {
        return unexpected(PacketReaderError::ByteArrayTooLong);
    }

    return reader.read_bytes(*length);
}

bool skip_login_signature(PacketReader& reader) {
    const auto present = reader.read_boolean();

    if (!present) {
        return false;
    }

    if (!*present) {
        return true;
    }

    const auto timestamp = reader.read_signed_64_bit_integer();
    const auto public_key = reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);
    const auto signature = reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);

    return timestamp && public_key && signature;
}

expected<array<byte, PLAYER_UUID_BYTE_COUNT>, LoginPacketDecodeError> read_uuid(PacketReader& reader, bool binary) {
    vector<byte> bytes;

    if (binary) {
        auto value = reader.read_bytes(PLAYER_UUID_BYTE_COUNT);

        if (!value) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        bytes = std::move(*value);
    } else {
        const auto value = reader.read_string(36);

        if (!value || (value->size() != 32 && value->size() != 36)) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        string digits;

        for (size_t index = 0; index < value->size(); ++index) {
            const bool separator_position = index == 8 || index == 13 || index == 18 || index == 23;
            const bool separator = value->size() == 36 && separator_position;

            if (separator) {
                if ((*value)[index] != '-') {
                    return unexpected(LoginPacketDecodeError::InvalidPacketData);
                }

                continue;
            }

            digits += (*value)[index];
        }

        auto decoded = decode_hex(digits, PLAYER_UUID_BYTE_COUNT);

        if (!decoded) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        bytes = std::move(*decoded);
    }

    if (bytes.size() != PLAYER_UUID_BYTE_COUNT) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    array<byte, PLAYER_UUID_BYTE_COUNT> result{};
    copy(bytes.begin(), bytes.end(), result.begin());

    return result;
}

bool skip_profile_properties(PacketReader& reader) {
    const auto count = reader.read_varint();

    if (
        !count ||
        *count < 0 ||
        static_cast<size_t>(*count) > MAXIMUM_PROFILE_PROPERTY_COUNT
    ) {
        return false;
    }

    for (int32_t index = 0; index < *count; ++index) {
        const auto name = reader.read_string(MAXIMUM_PROFILE_PROPERTY_BYTES);
        const auto value = reader.read_string(MAXIMUM_PROFILE_PROPERTY_BYTES);
        const auto signed_property = reader.read_boolean();

        if (!name || !value || !signed_property) {
            return false;
        }

        if (*signed_property && !reader.read_string(MAXIMUM_PROFILE_PROPERTY_BYTES)) {
            return false;
        }
    }

    return true;
}

}

expected<int32_t, LoginPacketDecodeError> decode_login_packet_identifier(span<const byte> packet_data) {
    PacketReader reader(packet_data);
    const auto identifier = reader.read_varint();

    if (!identifier) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    return *identifier;
}

expected<LoginStartPacket, LoginPacketDecodeError> decode_login_start_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ClientToServer);

    if (!definition) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, definition->login.start);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    auto username = reader.read_string(MAXIMUM_USERNAME_BYTE_COUNT);

    if (!username || (definition->login_layout.signature && !skip_login_signature(reader))) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    optional<array<byte, PLAYER_UUID_BYTE_COUNT>> uuid;
    const auto mode = definition->login_layout.uuid;
    bool has_uuid = mode == LoginUuidMode::Required;

    if (mode == LoginUuidMode::Optional) {
        const auto present = reader.read_boolean();

        if (!present) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        has_uuid = *present;
    }

    if (has_uuid) {
        const auto value = read_uuid(reader, true);

        if (!value) {
            return unexpected(value.error());
        }

        uuid = *value;
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return LoginStartPacket{std::move(*username), uuid};
}

expected<EncryptionRequestPacket, LoginPacketDecodeError> decode_encryption_request_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ServerToClient);

    if (!definition) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, definition->login.encryption_request);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    auto server_identifier = reader.read_string(MAXIMUM_SERVER_IDENTIFIER_BYTE_COUNT);
    auto public_key = read_encrypted_bytes(reader, definition->login_layout.short_byte_arrays);
    auto verify_token = read_encrypted_bytes(reader, definition->login_layout.short_byte_arrays);

    if (!server_identifier || !public_key || !verify_token) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    bool should_authenticate = true;

    if (definition->login_layout.authentication_flag) {
        const auto authenticate = reader.read_boolean();

        if (!authenticate) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        should_authenticate = *authenticate;
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return EncryptionRequestPacket{std::move(*server_identifier), std::move(*public_key), std::move(*verify_token), should_authenticate};
}

expected<EncryptionResponsePacket, LoginPacketDecodeError> decode_encryption_response_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ClientToServer);

    if (!definition) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, definition->login.encryption_response);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    auto secret = read_encrypted_bytes(reader, definition->login_layout.short_byte_arrays);
    bool has_token = true;

    if (definition->login_layout.signed_encryption_response) {
        const auto present = reader.read_boolean();

        if (!present) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        has_token = *present;
    }

    vector<byte> token;

    if (has_token) {
        auto value = read_encrypted_bytes(reader, definition->login_layout.short_byte_arrays);

        if (!value) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        token = std::move(*value);
    } else {
        const auto salt = reader.read_signed_64_bit_integer();

        if (!salt) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }

        const auto signature = reader.read_byte_array(MAXIMUM_ENCRYPTED_VALUE_BYTE_COUNT);

        if (!signature) {
            return unexpected(LoginPacketDecodeError::InvalidPacketData);
        }
    }

    if (!secret) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return EncryptionResponsePacket{std::move(*secret), std::move(token)};
}

expected<SetCompressionPacket, LoginPacketDecodeError> decode_set_compression_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ServerToClient);

    if (!definition || !definition->login.set_compression) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, *definition->login.set_compression);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    const auto threshold = reader.read_varint();

    if (!threshold) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return SetCompressionPacket{*threshold};
}

expected<LoginSuccessPacket, LoginPacketDecodeError> decode_login_success_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ServerToClient);

    if (!definition) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, definition->login.success);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    const auto uuid = read_uuid(reader, definition->login_layout.success_uuid_binary);
    auto username = reader.read_string(MAXIMUM_USERNAME_BYTE_COUNT);

    if (
        !uuid ||
        !username ||
        (definition->login_layout.success_properties && !skip_profile_properties(reader))
    ) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (definition->login_layout.strict_error_handling && !reader.read_boolean()) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (definition->login_layout.success_session_id && !read_uuid(reader, true)) {
        return unexpected(LoginPacketDecodeError::InvalidPacketData);
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return LoginSuccessPacket{std::move(*username), *uuid};
}

expected<void, LoginPacketDecodeError> decode_login_acknowledged_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto definition = login_definition(context, PacketDirection::ClientToServer);

    if (!definition || !definition->login.acknowledged) {
        return unexpected(LoginPacketDecodeError::UnsupportedPacketContext);
    }

    PacketReader reader(packet_data);
    const auto identifier_result = read_packet_identifier(reader, *definition->login.acknowledged);

    if (!identifier_result) {
        return unexpected(identifier_result.error());
    }

    if (reader.has_remaining_data()) {
        return unexpected(LoginPacketDecodeError::TrailingPacketData);
    }

    return {};
}

}
