// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"

#include <bit>

namespace m1tmc::test::research {

using m1tmc::test::append_string;
using m1tmc::test::append_varint;

inline void append_float(std::vector<std::byte>& bytes, float value) {
    append_big_endian(bytes, std::bit_cast<std::uint32_t>(value), 4);
}

inline void append_double(std::vector<std::byte>& bytes, double value) {
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(value), 8);
}

}
