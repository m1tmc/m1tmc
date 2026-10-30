// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/MinecraftFrameEncodeError.hpp"

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, MinecraftFrameEncodeError> encode_minecraft_frame(std::span<const std::byte> packet_data);

}
