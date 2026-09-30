#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <expected>
#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::unexpected;
using v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER;
using v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
using v772::supports_play_context;

expected<PlayPacketTransformResult, PlayPacketTransformError> transform_play_packet(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config) {
    if (!supports_play_context(context)) {
        return PlayPacketTransformResult::pass();
    }

    if (context.direction == PacketDirection::ClientToServer && packet.identifier == SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER && config.forced_held_item_slot) {
        const auto original = decode_held_item_slot_packet(packet, context);
        if (!original) {
            return unexpected(PlayPacketTransformError::PacketDecodingFailed);
        }
        if (original->slot == *config.forced_held_item_slot) {
            return PlayPacketTransformResult::pass();
        }
        auto replacement = encode_held_item_slot_packet(HeldItemSlotPacket{*config.forced_held_item_slot}, context);
        if (!replacement) {
            return unexpected(PlayPacketTransformError::PacketEncodingFailed);
        }
        return PlayPacketTransformResult::modify(move(*replacement));
    }

    if (context.direction == PacketDirection::ServerToClient && packet.identifier == CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER && config.forced_difficulty) {
        const auto original = decode_difficulty_packet(packet, context);
        if (!original) {
            return unexpected(PlayPacketTransformError::PacketDecodingFailed);
        }
        if (original->difficulty == *config.forced_difficulty) {
            return PlayPacketTransformResult::pass();
        }
        auto replacement = encode_difficulty_packet(DifficultyPacket{*config.forced_difficulty, original->locked}, context);
        if (!replacement) {
            return unexpected(PlayPacketTransformError::PacketEncodingFailed);
        }
        return PlayPacketTransformResult::modify(move(*replacement));
    }

    return PlayPacketTransformResult::pass();
}

}
