// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_MINECRAFT_PACKET_BYTES = 8 * 1024 * 1024;
inline constexpr std::size_t MINECRAFT_READ_BUFFER_BYTES = 64 * 1024;
inline constexpr std::size_t MAXIMUM_FRAME_LENGTH_BYTES = 5;
inline constexpr std::size_t MAXIMUM_FRAME_BUFFER_BYTES = MAXIMUM_MINECRAFT_PACKET_BYTES + MINECRAFT_READ_BUFFER_BYTES + MAXIMUM_FRAME_LENGTH_BYTES;

struct MinecraftFrame {
    std::vector<std::byte> packet_data;
};

}
