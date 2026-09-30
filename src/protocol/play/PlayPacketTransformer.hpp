#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"
#include "protocol/play/PlayPacketDecodeError.hpp"

#include <expected>
#include <optional>

namespace m1tmc {

std::expected<std::optional<MinecraftPacket>, PlayPacketDecodeError>
transform_play_packet(const MinecraftPacket& packet, PacketDirection direction);

}
