#include "protocol/play/rules/ForceDifficultyRule.hpp"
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
using v772::supports_play_context;

expected<PlayPacketTransformResult, PlayPacketTransformError> apply_force_difficulty_rule(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config) {
    if (!config.forced_difficulty || !supports_play_context(context) || context.direction != PacketDirection::ServerToClient || packet.identifier != CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER) {
        return PlayPacketTransformResult::pass();
    }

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

}
