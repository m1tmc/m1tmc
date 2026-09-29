#include "protocol/play/PlayPacketDecoder.hpp"

#include "codec/PacketReader.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::span;
using std::unexpected;

namespace {

constexpr int32_t CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = 0x26;
constexpr int32_t SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = 0x1B;

}

expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(
    span<const byte> packet_data,
    PacketDirection direction
) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    const int32_t expected_identifier =
        direction == PacketDirection::ServerToClient
            ? CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER
            : SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;

    if (*packet_identifier != expected_identifier) {
        return unexpected(PlayPacketDecodeError::UnexpectedPacketIdentifier);
    }

    const auto keep_alive_identifier = packet_reader.read_signed_64_bit_integer();

    if (!keep_alive_identifier) {
        return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(PlayPacketDecodeError::TrailingPacketData);
    }

    return KeepAlivePacket{*keep_alive_identifier};
}

}
