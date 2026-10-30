// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/MinecraftPacketEncodeError.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, MinecraftPacketEncodeError> encode_minecraft_packet(const MinecraftPacket& packet);

}
