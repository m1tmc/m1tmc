// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstdint>

namespace m1tmc::world_detail {

inline std::int32_t chunk_coordinate(std::int32_t value) {
    return value / 16 - (value % 16 < 0 ? 1 : 0);
}

}
