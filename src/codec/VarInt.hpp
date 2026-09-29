#pragma once

#include "codec/DecodedVarInt.hpp"
#include "codec/VarIntError.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>

namespace m1tmc {

std::expected<std::optional<DecodedVarInt>, VarIntError> decode_varint(std::span<const std::byte> encoded_data);

}
