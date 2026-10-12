#include "protocol/HandshakePacketDecoder.hpp"

#include "codec/PacketReader.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::size_t;
using std::span;
using std::unexpected;

namespace {

constexpr int32_t HANDSHAKE_PACKET_IDENTIFIER = 0x00;
constexpr int32_t STATUS_INTENT_IDENTIFIER = 1;
constexpr int32_t LOGIN_INTENT_IDENTIFIER = 2;
constexpr int32_t TRANSFER_INTENT_IDENTIFIER = 3;
constexpr size_t MAXIMUM_SERVER_ADDRESS_ENCODED_BYTE_COUNT = 1'020;

expected<HandshakeIntent, HandshakePacketDecodeError> decode_handshake_intent(int32_t intent_identifier) {
    switch (intent_identifier) {
        case STATUS_INTENT_IDENTIFIER:
            return HandshakeIntent::Status;
        case LOGIN_INTENT_IDENTIFIER:
            return HandshakeIntent::Login;
        case TRANSFER_INTENT_IDENTIFIER:
            return HandshakeIntent::Transfer;
        default:
            return unexpected(HandshakePacketDecodeError::InvalidIntent);
    }
}

}

expected<HandshakePacket, HandshakePacketDecodeError> decode_handshake_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(HandshakePacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != HANDSHAKE_PACKET_IDENTIFIER) {
        return unexpected(HandshakePacketDecodeError::UnexpectedPacketIdentifier);
    }

    const auto protocol_version = packet_reader.read_varint();
    const auto server_address = packet_reader.read_string(MAXIMUM_SERVER_ADDRESS_ENCODED_BYTE_COUNT);
    const auto server_port = packet_reader.read_unsigned_short();
    const auto intent_identifier = packet_reader.read_varint();

    if (!protocol_version || !server_address || !server_port || !intent_identifier) {
        return unexpected(HandshakePacketDecodeError::InvalidPacketData);
    }

    const auto intent = decode_handshake_intent(*intent_identifier);

    if (!intent) {
        return unexpected(intent.error());
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(HandshakePacketDecodeError::TrailingPacketData);
    }

    return HandshakePacket{*protocol_version, *server_address, *server_port, *intent};
}

}
