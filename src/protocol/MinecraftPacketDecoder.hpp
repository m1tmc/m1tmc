// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"

#include <cstddef>
#include <expected>
#include <span>

namespace m1tmc {

enum class MinecraftPacketDecodeError { MalformedIdentifier, IncompleteIdentifier, InvalidIdentifier };

std::expected<MinecraftPacket, MinecraftPacketDecodeError> decode_minecraft_packet(std::span<const std::byte> packet_data);

}
