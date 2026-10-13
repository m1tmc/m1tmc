#include "protocol/versions/v772/PlayPacketCodecs.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"

#include <utility>
#include <vector>

namespace m1tmc::v772 {

using std::byte;
using std::move;
using std::vector;

using std::expected;
using std::int32_t;
using std::optional;
using std::unexpected;

namespace {

int32_t get_keep_alive_packet_identifier(const PacketContext& context) {
    return context.direction == PacketDirection::ServerToClient
        ? CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER
        : SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;
}

}

expected<KeepAlivePacket, PlayPacketDecodeError> decode_keep_alive(const MinecraftPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context)) {
        return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }

    if (packet.identifier != get_keep_alive_packet_identifier(context)) {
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

expected<HeldItemSlotPacket, PlayPacketDecodeError> decode_held_item_slot(const MinecraftPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context)) {
        return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }

    if (context.direction != PacketDirection::ClientToServer || packet.identifier != SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER) {
        return unexpected(PlayPacketDecodeError::UnexpectedPacketIdentifier);
    }

    PacketReader packet_reader(packet.payload);
    const auto slot = packet_reader.read_unsigned_short();

    if (!slot || *slot > 8) {
        return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(PlayPacketDecodeError::TrailingPacketData);
    }

    return HeldItemSlotPacket{*slot};
}

expected<optional<TypedPlayPacket>, PlayPacketDecodeError> decode_typed(const MinecraftPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context)) {
        return optional<TypedPlayPacket>{};
    }

    if (context.direction == PacketDirection::ClientToServer && packet.identifier == SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER) {
        const auto held_item_slot = decode_held_item_slot(packet, context);

        if (!held_item_slot) {
            return unexpected(held_item_slot.error());
        }

        return optional<TypedPlayPacket>{TypedPlayPacket{*held_item_slot}};
    }

    if (context.direction == PacketDirection::ServerToClient && packet.identifier == CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER) {
        const auto difficulty = decode_difficulty(packet, context);

        if (!difficulty) {
            return unexpected(difficulty.error());
        }

        return optional<TypedPlayPacket>{TypedPlayPacket{*difficulty}};
    }

    if (packet.identifier == get_keep_alive_packet_identifier(context)) {
        const auto keep_alive = decode_keep_alive(packet, context);

        if (!keep_alive) {
            return unexpected(keep_alive.error());
        }

        return optional<TypedPlayPacket>{TypedPlayPacket{*keep_alive}};
    }

    return optional<TypedPlayPacket>{};
}

expected<DifficultyPacket, PlayPacketDecodeError> decode_difficulty(const MinecraftPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context)) {
        return unexpected(PlayPacketDecodeError::UnsupportedPacketContext);
    }

    if (context.direction != PacketDirection::ServerToClient || packet.identifier != CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER) {
        return unexpected(PlayPacketDecodeError::UnexpectedPacketIdentifier);
    }

    PacketReader packet_reader(packet.payload);

    const auto difficulty = packet_reader.read_varint();
    const auto locked = packet_reader.read_boolean();

    if (!difficulty || !locked) {
        return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    Difficulty decoded_difficulty;

    switch (*difficulty) {
        case 0:
            decoded_difficulty = Difficulty::Peaceful;
            break;
        case 1:
            decoded_difficulty = Difficulty::Easy;
            break;
        case 2:
            decoded_difficulty = Difficulty::Normal;
            break;
        case 3:
            decoded_difficulty = Difficulty::Hard;
            break;
        default:
            return unexpected(PlayPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(PlayPacketDecodeError::TrailingPacketData);
    }

    return DifficultyPacket{decoded_difficulty, *locked};
}

expected<MinecraftPacket, PlayPacketEncodeError> encode_difficulty(const DifficultyPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context) || context.direction != PacketDirection::ServerToClient) {
        return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }

    const auto difficulty = static_cast<int32_t>(packet.difficulty);
    if (difficulty < 0 || difficulty > 3) {
        return unexpected(PlayPacketEncodeError::InvalidPacketData);
    }

    auto payload = encode_varint(difficulty);
    payload.push_back(packet.locked ? byte{1} : byte{0});
    return MinecraftPacket{CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, move(payload)};
}

expected<MinecraftPacket, PlayPacketEncodeError> encode_held_item_slot(const HeldItemSlotPacket& packet, const PacketContext& context) {
    if (!v772::supports_play_context(context) || context.direction != PacketDirection::ClientToServer) {
        return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }
    if (packet.slot > 8) {
        return unexpected(PlayPacketEncodeError::InvalidPacketData);
    }

    const byte high_byte = static_cast<byte>(packet.slot >> 8);
    const byte low_byte = static_cast<byte>(packet.slot & 0xFF);
    return MinecraftPacket{SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {high_byte, low_byte}};
}

}
