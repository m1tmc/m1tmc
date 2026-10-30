// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace m1tmc {

struct MinecraftPacket {
    std::int32_t identifier;
    std::vector<std::byte> payload;
};

}
