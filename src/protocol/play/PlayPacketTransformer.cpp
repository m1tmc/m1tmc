#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformPipeline.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <array>
#include <utility>

namespace m1tmc {

using std::array;
using std::expected;
using std::move;
using std::unexpected;
using v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER;
using v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER;
using v772::supports_play_context;

namespace {

expected<PlayPacketTransformResult, PlayPacketTransformError> apply_force_difficulty_rule(const MinecraftPacket& packet,
    const PacketContext& context, const PlayPacketTransformConfig& config) {
    if (!config.forced_difficulty || !supports_play_context(context)) {
        return PlayPacketTransformResult::pass();
    }
    if (context.direction != PacketDirection::ServerToClient || packet.identifier != CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER) {
        return PlayPacketTransformResult::pass();
    }

    const auto original = decode_difficulty_packet(packet, context);
    if (!original) {
        return unexpected(PlayPacketTransformError::PacketDecodingFailed);
    }
    if (original->difficulty == *config.forced_difficulty) {
        return PlayPacketTransformResult::pass();
    }

    const DifficultyPacket edited{*config.forced_difficulty, original->locked};
    auto replacement = encode_difficulty_packet(edited, context);
    if (!replacement) {
        return unexpected(PlayPacketTransformError::PacketEncodingFailed);
    }
    return PlayPacketTransformResult::modify(move(*replacement));
}

expected<PlayPacketTransformResult, PlayPacketTransformError> apply_force_held_item_slot_rule(const MinecraftPacket& packet,
    const PacketContext& context, const PlayPacketTransformConfig& config) {
    if (!config.forced_held_item_slot || !supports_play_context(context)) {
        return PlayPacketTransformResult::pass();
    }
    if (context.direction != PacketDirection::ClientToServer || packet.identifier != SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER) {
        return PlayPacketTransformResult::pass();
    }

    const auto original = decode_held_item_slot_packet(packet, context);
    if (!original) {
        return unexpected(PlayPacketTransformError::PacketDecodingFailed);
    }
    if (original->slot == *config.forced_held_item_slot) {
        return PlayPacketTransformResult::pass();
    }

    const HeldItemSlotPacket edited{*config.forced_held_item_slot};
    auto replacement = encode_held_item_slot_packet(edited, context);
    if (!replacement) {
        return unexpected(PlayPacketTransformError::PacketEncodingFailed);
    }
    return PlayPacketTransformResult::modify(move(*replacement));
}

constexpr array RULES{
    PlayPacketTransformRule{"force_difficulty", apply_force_difficulty_rule},
    PlayPacketTransformRule{"force_held_slot", apply_force_held_item_slot_rule}
};

}

expected<PlayPacketTransformResult, PlayPacketTransformError> transform_play_packet(const MinecraftPacket& packet,
    const PacketContext& context, const PlayPacketTransformConfig& config) {
    return run_play_packet_transform_pipeline(packet, context, config, RULES);
}

}
