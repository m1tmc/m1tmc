// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/MinecraftCompressionError.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, MinecraftCompressionError> decode_compressed_packet(
    std::span<const std::byte> compressed_packet_data, std::int32_t compression_threshold);
std::expected<std::vector<std::byte>, MinecraftCompressionError> encode_compressed_packet(
    std::span<const std::byte> packet_data, std::int32_t compression_threshold);

}
