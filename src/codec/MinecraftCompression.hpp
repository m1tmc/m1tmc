// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

enum class MinecraftCompressionError {
    InvalidCompressionThreshold,
    MalformedDataLength,
    IncompleteDataLength,
    InvalidDataLength,
    PacketTooLarge,
    UncompressedPacketAtOrAboveThreshold,
    CompressedPacketBelowThreshold,
    CompressionFailed,
    DecompressionFailed
};

std::expected<std::vector<std::byte>, MinecraftCompressionError> compress_zlib_payload(std::span<const std::byte> packet_data);
std::expected<std::vector<std::byte>, MinecraftCompressionError> decompress_zlib_payload(std::span<const std::byte> compressed_data, std::optional<std::size_t> expected_size, std::size_t maximum_output_bytes);
std::expected<std::vector<std::byte>, MinecraftCompressionError> decompress_gzip_payload(std::span<const std::byte> compressed_data, std::size_t maximum_output_bytes);
std::expected<std::vector<std::byte>, MinecraftCompressionError> compress_gzip_payload(std::span<const std::byte> data);

std::expected<std::vector<std::byte>, MinecraftCompressionError> decode_compressed_packet(std::span<const std::byte> compressed_packet_data, std::int32_t compression_threshold);
std::expected<std::vector<std::byte>, MinecraftCompressionError> encode_compressed_packet(std::span<const std::byte> packet_data, std::int32_t compression_threshold);

}
