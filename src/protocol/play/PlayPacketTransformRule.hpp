#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include "protocol/play/PlayPacketTransformError.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

using PlayPacketTransformFunction = std::expected<PlayPacketTransformResult, PlayPacketTransformError> (*)(const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&);

struct PlayPacketTransformRule {
    std::string_view name;
    PlayPacketTransformFunction apply;
};

}
