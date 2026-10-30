// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/MinecraftPacketDecodeError.hpp"

#include <cstddef>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<MinecraftPacket, MinecraftPacketDecodeError> decode_minecraft_packet(std::span<const std::byte> packet_data);

}
