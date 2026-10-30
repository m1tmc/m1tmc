// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>

namespace m1tmc {

struct DecodedVarInt {
    std::int32_t value;
    std::size_t encoded_byte_count;
};

}
