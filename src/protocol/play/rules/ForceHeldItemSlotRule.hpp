#pragma once

#include "protocol/play/PlayPacketTransformRule.hpp"

namespace m1tmc {

std::expected<PlayPacketTransformResult, PlayPacketTransformError> apply_force_held_item_slot_rule(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config);

}
