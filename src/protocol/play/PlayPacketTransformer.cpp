#include "protocol/play/PlayPacketTransformer.hpp"

#include "codec/VarInt.hpp"
#include "protocol/play/DifficultyPacket.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::unexpected;
using std::vector;

namespace {

constexpr int32_t CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER = 0x0A;
constexpr int32_t SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER = 0x34;

}

expected<PlayPacketTransformResult, PlayPacketDecodeError> transform_play_packet(const MinecraftPacket& packet, PacketDirection direction, const PlayPacketTransformConfig& config) {
    if (direction == PacketDirection::ClientToServer && packet.identifier == SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER && config.forced_held_item_slot) {
        const auto held_item_slot = decode_held_item_slot_packet(packet, direction);

        if (!held_item_slot) {
            return unexpected(held_item_slot.error());
        }

        if (held_item_slot->slot == *config.forced_held_item_slot) {
            return PlayPacketTransformResult::pass();
        }

        const std::uint16_t forced_slot = *config.forced_held_item_slot;
        vector<byte> transformed_payload{
            byte{static_cast<unsigned char>((forced_slot >> 8) & 0xFF)},
            byte{static_cast<unsigned char>(forced_slot & 0xFF)}
        };

        return PlayPacketTransformResult::modify(MinecraftPacket{packet.identifier, move(transformed_payload)});
    }

    if (direction == PacketDirection::ServerToClient && packet.identifier == CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER && config.forced_difficulty) {
        const auto difficulty = decode_difficulty_packet(packet, direction);

        if (!difficulty) {
            return unexpected(difficulty.error());
        }

        if (difficulty->difficulty == *config.forced_difficulty) {
            return PlayPacketTransformResult::pass();
        }

        vector<byte> transformed_payload = encode_varint(static_cast<int32_t>(*config.forced_difficulty));
        transformed_payload.push_back(byte{static_cast<unsigned char>(difficulty->locked ? 1 : 0)});

        return PlayPacketTransformResult::modify(MinecraftPacket{packet.identifier, move(transformed_payload)});
    }

    return PlayPacketTransformResult::pass();
}

}
