// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <expected>

namespace m1tmc {

enum class PacketValidationError { InvalidPacketData, TrailingPacketData };

std::expected<void, PacketValidationError> validate_play_packet(const MinecraftPacket& packet, const PacketContext& context);

}
