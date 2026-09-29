#pragma once

#include <array>
#include <cstddef>

namespace m1tmc {

inline constexpr std::size_t MINECRAFT_SHARED_SECRET_BYTE_COUNT = 16;
using MinecraftSharedSecret = std::array<std::byte, MINECRAFT_SHARED_SECRET_BYTE_COUNT>;

}
