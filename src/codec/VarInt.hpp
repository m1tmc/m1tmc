// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/DecodedVarInt.hpp"
#include "codec/VarIntError.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

std::expected<std::optional<DecodedVarInt>, VarIntError> decode_varint(std::span<const std::byte> encoded_data);
std::vector<std::byte> encode_varint(std::int32_t value);

}
