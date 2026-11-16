// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace m1tmc {

struct StructuredPacket;

struct WorldDimension {
    std::string name;
    std::int32_t min_y = 0;
    std::int32_t height = 0;
    bool available = false;
    bool transmitted = false;
    std::optional<bool> skylight = {};
};

struct WorldRegistryData {
    std::vector<WorldDimension> dimensions;
    std::uint32_t biome_count = 0;
    std::vector<std::uint16_t> biome_ids;
};

enum class WorldChunkStatus { Decoded, Unavailable, Unloaded, ResourceLimited };

struct WorldFace {
    std::uint16_t y;
    std::uint16_t state;
    std::uint8_t x;
    std::uint8_t z;
    std::uint8_t side;
};

struct WorldMesh {
    std::uint64_t sequence = 0;
    std::vector<WorldFace> faces;
    bool limited = false;
    std::size_t bytes() const;
};

struct WorldChunk {
    std::int32_t x = 0;
    std::int32_t z = 0;
    std::int32_t min_y = 0;
    std::int32_t height = 0;
    WorldChunkStatus status = WorldChunkStatus::Unavailable;
    std::uint64_t sequence = 0;
    std::uint64_t loaded_sequence = 0;
    std::vector<std::uint16_t> blocks;
    std::shared_ptr<const WorldMesh> mesh;
    std::size_t bytes() const;
};

struct WorldBlockUpdate {
    std::int32_t x;
    std::int32_t y;
    std::int32_t z;
    std::uint16_t state;
};

std::optional<std::string> decode_world_name(const StructuredPacket& packet, std::span<const std::byte> payload,
    const ChunkPacketLayout& layout, std::size_t maximum_bytes = 256);
std::expected<WorldRegistryData, std::string> decode_world_registry_codec(std::span<const std::byte> payload, bool named = false, bool fixed_height = false,
    bool sparse_biomes = false, std::span<const std::uint16_t> fixed_biome_ids = {});
std::expected<WorldDimension, std::string> decode_world_inline_dimension(std::span<const std::byte> payload, bool fixed_height = false);
bool world_air(std::uint16_t state, const ChunkPacketLayout& layout);
std::expected<std::vector<WorldDimension>, std::string> decode_world_dimensions(std::span<const std::byte> payload);
std::expected<std::optional<std::uint32_t>, std::string> decode_world_biome_count(std::span<const std::byte> payload);
std::expected<WorldChunk, std::string> decode_chunk_packet(
    std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<std::uint32_t> biome_count = {},
    const WorldChunk* previous = nullptr, std::span<const std::uint16_t> biome_ids = {});
std::expected<std::vector<WorldChunk>, std::string> decode_bulk_chunk_packet(
    std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout);
std::expected<void, std::string> validate_world_light_packet(
    std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout);
std::expected<std::vector<WorldBlockUpdate>, std::string> decode_world_block_updates(
    std::span<const std::byte> payload, bool section, const ChunkPacketLayout& layout);

}
