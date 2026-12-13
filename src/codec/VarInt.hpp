// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

struct DecodedVarInt {
    std::int32_t value;
    std::size_t encoded_byte_count;
};

struct DecodedVarLong {
    std::int64_t value;
    std::size_t encoded_byte_count;
};

enum class VarIntError { TooLong };

std::expected<std::optional<DecodedVarInt>, VarIntError> decode_varint(std::span<const std::byte> encoded_data);
std::vector<std::byte> encode_varint(std::int32_t value);

std::expected<std::optional<DecodedVarLong>, VarIntError> decode_varlong(std::span<const std::byte> encoded_data);
std::vector<std::byte> encode_varlong(std::int64_t value);

}
