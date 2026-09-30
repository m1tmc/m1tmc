#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformPipeline.hpp"
#include "protocol/play/rules/ForceDifficultyRule.hpp"
#include "protocol/play/rules/ForceHeldItemSlotRule.hpp"

#include <array>
#include <expected>

namespace m1tmc {

using std::array;
using std::expected;

namespace {

constexpr array RULES{
    PlayPacketTransformRule{"force_difficulty", apply_force_difficulty_rule},
    PlayPacketTransformRule{"force_held_slot", apply_force_held_item_slot_rule}
};

}

expected<PlayPacketTransformResult, PlayPacketTransformError> transform_play_packet(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config) {
    return run_play_packet_transform_pipeline(packet, context, config, RULES);
}

}
