#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/play/PlayPacketTransformError.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"

#include <expected>

namespace m1tmc {

std::expected<PlayPacketTransformResult, PlayPacketTransformError> transform_play_packet(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config);

}
