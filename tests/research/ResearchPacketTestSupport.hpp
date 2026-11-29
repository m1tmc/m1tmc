// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"

#include <bit>

namespace m1tmc::test::research {

inline void append_varint(std::vector<std::byte>& bytes, std::int32_t value) {
    const auto encoded = encode_varint(value);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

inline void append_string(std::vector<std::byte>& bytes, std::string_view value) {
    const auto encoded = encode_minecraft_string(value);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

inline void append_float(std::vector<std::byte>& bytes, float value) {
    append_big_endian(bytes, std::bit_cast<std::uint32_t>(value), 4);
}

inline void append_double(std::vector<std::byte>& bytes, double value) {
    append_big_endian(bytes, std::bit_cast<std::uint64_t>(value), 8);
}

}
