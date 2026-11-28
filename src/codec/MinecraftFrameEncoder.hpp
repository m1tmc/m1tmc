// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

enum class MinecraftFrameEncodeError { PacketTooLarge, InvalidPacketLength };

std::expected<std::vector<std::byte>, MinecraftFrameEncodeError> encode_minecraft_frame(std::span<const std::byte> packet_data);

}
