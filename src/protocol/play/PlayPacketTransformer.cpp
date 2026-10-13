#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformPipeline.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <utility>

namespace m1tmc {

using std::array;
using std::expected;
using std::move;
using std::unexpected;

namespace {

expected<PlayPacketTransformResult, PlayPacketTransformError> apply_force_difficulty_rule(const MinecraftPacket& packet,
    const PacketContext& context, const PlayPacketTransformConfig& config) {
    if (!config.forced_difficulty || !supports_play_context(context)) {
        return PlayPacketTransformResult::pass();
    }
    if (context.direction != PacketDirection::ServerToClient || !is_play_packet(packet.identifier, "difficulty", context)) {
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
    if (context.direction != PacketDirection::ClientToServer || !is_play_packet(packet.identifier, "held_item_slot", context)) {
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
