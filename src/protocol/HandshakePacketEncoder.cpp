#include "protocol/HandshakePacketEncoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::string;
using std::unexpected;
using std::vector;

namespace {

constexpr int32_t HANDSHAKE_PACKET_IDENTIFIER = 0x00;
constexpr int32_t STATUS_INTENT_IDENTIFIER = 1;
constexpr int32_t LOGIN_INTENT_IDENTIFIER = 2;
constexpr int32_t TRANSFER_INTENT_IDENTIFIER = 3;
constexpr std::size_t MAXIMUM_SERVER_ADDRESS_ENCODED_BYTE_COUNT = 1'020;

expected<int32_t, HandshakePacketEncodeError> encode_intent_identifier(HandshakeIntent intent) {
    if (intent == HandshakeIntent::Status) {
        return STATUS_INTENT_IDENTIFIER;
    }

    if (intent == HandshakeIntent::Login) {
        return LOGIN_INTENT_IDENTIFIER;
    }

    if (intent == HandshakeIntent::Transfer) {
        return TRANSFER_INTENT_IDENTIFIER;
    }

    return unexpected(HandshakePacketEncodeError::InvalidIntent);
}

void append_bytes(vector<byte>& destination, const vector<byte>& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

}

expected<vector<byte>, HandshakePacketEncodeError> encode_handshake_packet(const HandshakePacket& handshake_packet) {
    if (handshake_packet.server_address.size() > MAXIMUM_SERVER_ADDRESS_ENCODED_BYTE_COUNT ||
        handshake_packet.server_address.size() > static_cast<std::size_t>(std::numeric_limits<int32_t>::max())) {
        return unexpected(HandshakePacketEncodeError::ServerAddressTooLong);
    }

    const auto intent_identifier = encode_intent_identifier(handshake_packet.intent);

    if (!intent_identifier) {
        return unexpected(intent_identifier.error());
    }

    vector<byte> packet_data;

    append_bytes(packet_data, encode_varint(HANDSHAKE_PACKET_IDENTIFIER));
    append_bytes(packet_data, encode_varint(handshake_packet.protocol_version));
    append_bytes(packet_data, encode_varint(static_cast<int32_t>(handshake_packet.server_address.size())));

    for (const char character : handshake_packet.server_address) {
        packet_data.push_back(static_cast<byte>(static_cast<unsigned char>(character)));
    }

    packet_data.push_back(static_cast<byte>((handshake_packet.server_port >> 8) & 0xFF));
    packet_data.push_back(static_cast<byte>(handshake_packet.server_port & 0xFF));

    append_bytes(packet_data, encode_varint(*intent_identifier));

    return packet_data;
}

}
