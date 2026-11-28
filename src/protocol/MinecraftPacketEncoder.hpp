// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

enum class MinecraftPacketEncodeError { InvalidIdentifier };

std::expected<std::vector<std::byte>, MinecraftPacketEncodeError> encode_minecraft_packet(const MinecraftPacket& packet);

}
