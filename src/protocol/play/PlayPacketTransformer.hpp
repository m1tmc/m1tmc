#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"
#include "protocol/play/PlayPacketDecodeError.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"

#include <expected>

namespace m1tmc {

std::expected<PlayPacketTransformResult, PlayPacketDecodeError> transform_play_packet(const MinecraftPacket& packet, PacketDirection direction, const PlayPacketTransformConfig& config);

}
