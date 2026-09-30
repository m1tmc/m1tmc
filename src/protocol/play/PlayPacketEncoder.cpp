#include "protocol/play/PlayPacketEncoder.hpp"

#include "codec/VarInt.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::unexpected;
using std::vector;
using v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER;
using v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
using v772::supports_play_context;

expected<MinecraftPacket, PlayPacketEncodeError> encode_difficulty_packet(const DifficultyPacket& packet, const PacketContext& context) {
    if (!supports_play_context(context) || context.direction != PacketDirection::ServerToClient) {
        return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }

    const auto difficulty = static_cast<int32_t>(packet.difficulty);
    if (difficulty < 0 || difficulty > 3) {
        return unexpected(PlayPacketEncodeError::InvalidPacketData);
    }

    auto payload = encode_varint(difficulty);
    payload.push_back(byte{static_cast<unsigned char>(packet.locked ? 1 : 0)});
    return MinecraftPacket{CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER, move(payload)};
}

expected<MinecraftPacket, PlayPacketEncodeError> encode_held_item_slot_packet(const HeldItemSlotPacket& packet, const PacketContext& context) {
    if (!supports_play_context(context) || context.direction != PacketDirection::ClientToServer) {
        return unexpected(PlayPacketEncodeError::UnsupportedPacketContext);
    }
    if (packet.slot > 8) {
        return unexpected(PlayPacketEncodeError::InvalidPacketData);
    }

    vector<byte> payload{byte{static_cast<unsigned char>(packet.slot >> 8)}, byte{static_cast<unsigned char>(packet.slot & 0xFF)}};
    return MinecraftPacket{SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, move(payload)};
}

}
