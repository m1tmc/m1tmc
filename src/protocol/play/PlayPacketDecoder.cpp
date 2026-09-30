#include "protocol/play/PlayPacketDecoder.hpp"

#include "codec/PacketReader.hpp"

#include <cstdint>
#include <expected>
#include <optional>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::optional;
using std::unexpected;

namespace {

constexpr int32_t CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = 0x26;
constexpr int32_t SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = 0x1B;

int32_t get_keep_alive_packet_identifier(PacketDirection direction) {
    return direction == PacketDirection::ServerToClient
        ? CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER
        : SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;
}

}

expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive_packet(const MinecraftPacket& packet, PacketDirection direction) {
    if (packet.identifier != get_keep_alive_packet_identifier(direction)) {
        return unexpected(PlayPacketDecodeError::UnexpectedPacketIdentifier);
    }

    PacketReader packet_reader(packet.payload);
    const auto keep_alive_identifier = packet_reader.read_signed_64_bit_integer();

    if (!keep_alive_identifier) {
        return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(PlayPacketDecodeError::TrailingPacketData);
    }

    return KeepAlivePacket{*keep_alive_identifier};
}

expected<optional<TypedPlayPacket>, PlayPacketDecodeError>
decode_typed_play_packet(const MinecraftPacket& packet, PacketDirection direction) {
    if (packet.identifier != get_keep_alive_packet_identifier(direction)) {
        return optional<TypedPlayPacket>{};
    }

    const auto keep_alive = decode_keep_alive_packet(packet, direction);
    if (!keep_alive) {
        return unexpected(keep_alive.error());
    }

    return optional<TypedPlayPacket>{TypedPlayPacket{*keep_alive}};
}

}
