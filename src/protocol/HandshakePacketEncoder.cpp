// SPDX-License-Identifier: MPL-2.0

#include "protocol/HandshakePacketEncoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::unexpected;
using std::vector;

namespace {

expected<int32_t, HandshakePacketEncodeError> encode_intent_identifier(HandshakeIntent intent) {
    switch (intent) {
        case HandshakeIntent::Status:
            return HANDSHAKE_STATUS_INTENT_IDENTIFIER;
        case HandshakeIntent::Login:
            return HANDSHAKE_LOGIN_INTENT_IDENTIFIER;
        case HandshakeIntent::Transfer:
            return HANDSHAKE_TRANSFER_INTENT_IDENTIFIER;
    }

    return unexpected(HandshakePacketEncodeError::InvalidIntent);
}

void append_varint(vector<byte>& destination, int32_t value) {
    const vector<byte> encoded_value = encode_varint(value);
    destination.insert(destination.end(), encoded_value.begin(), encoded_value.end());
}

}

expected<vector<byte>, HandshakePacketEncodeError> encode_handshake_packet(const HandshakePacket& handshake_packet) {
    if (handshake_packet.server_address.size() > MAXIMUM_HANDSHAKE_SERVER_ADDRESS_ENCODED_BYTE_COUNT) {
        return unexpected(HandshakePacketEncodeError::ServerAddressTooLong);
    }

    const auto intent_identifier = encode_intent_identifier(handshake_packet.intent);

    if (!intent_identifier) {
        return unexpected(intent_identifier.error());
    }

    vector<byte> packet_data = encode_varint(HANDSHAKE_PACKET_IDENTIFIER);
    append_varint(packet_data, handshake_packet.protocol_version);
    append_varint(packet_data, static_cast<int32_t>(handshake_packet.server_address.size()));

    for (const char character : handshake_packet.server_address) {
        packet_data.push_back(static_cast<byte>(static_cast<unsigned char>(character)));
    }

    packet_data.push_back(static_cast<byte>((handshake_packet.server_port >> 8) & 0xFF));
    packet_data.push_back(static_cast<byte>(handshake_packet.server_port & 0xFF));

    append_varint(packet_data, *intent_identifier);

    return packet_data;
}

}
