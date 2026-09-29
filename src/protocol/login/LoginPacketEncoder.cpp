#include "protocol/login/LoginPacketEncoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::numeric_limits;
using std::span;
using std::unexpected;
using std::vector;

namespace {

constexpr int32_t ENCRYPTION_RESPONSE_PACKET_IDENTIFIER = 0x01;

expected<void, LoginPacketEncodeError> append_byte_array(vector<byte>& encoded_packet, span<const byte> value) {
    if (value.size() > static_cast<std::size_t>(numeric_limits<int32_t>::max())) {
        return unexpected(LoginPacketEncodeError::ValueTooLarge);
    }

    const vector<byte> encoded_length = encode_varint(static_cast<int32_t>(value.size()));

    encoded_packet.insert(encoded_packet.end(), encoded_length.begin(), encoded_length.end());
    encoded_packet.insert(encoded_packet.end(), value.begin(), value.end());

    return {};
}

}

expected<vector<byte>, LoginPacketEncodeError> encode_encryption_response_packet(const EncryptionResponsePacket& encryption_response_packet) {
    vector<byte> encoded_packet = encode_varint(ENCRYPTION_RESPONSE_PACKET_IDENTIFIER);

    if (!append_byte_array(encoded_packet, encryption_response_packet.encrypted_shared_secret)) {
        return unexpected(LoginPacketEncodeError::ValueTooLarge);
    }

    if (!append_byte_array(encoded_packet, encryption_response_packet.encrypted_verify_token)) {
        return unexpected(LoginPacketEncodeError::ValueTooLarge);
    }

    return encoded_packet;
}

}
