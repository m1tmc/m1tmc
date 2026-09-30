#pragma once

#include "protocol/play/PlayPacketTransformRule.hpp"

#include <span>

namespace m1tmc {

std::expected<PlayPacketTransformResult, PlayPacketTransformError> run_play_packet_transform_pipeline(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config, std::span<const PlayPacketTransformRule> rules);

}
