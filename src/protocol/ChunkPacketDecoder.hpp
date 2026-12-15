// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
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

using WorldLightLayers = std::map<int, std::shared_ptr<const std::vector<std::byte>>>;

struct WorldLighting {
    WorldLightLayers sky;
    WorldLightLayers block;

    std::size_t bytes() const;
};

struct WorldBlockEntity {
    std::string type;
    std::optional<std::uint32_t> type_id;
    std::optional<std::uint8_t> action;
    std::uint64_t sequence = 0;
    std::size_t nbt_bytes = 0;
    std::string summary;
};

struct WorldLightUpdate {
    std::int32_t x;
    std::int32_t z;
    WorldLighting lighting;
};

struct WorldBiomeUpdate {
    std::int32_t x;
    std::int32_t z;
    std::vector<std::uint16_t> biomes;
};

struct WorldBlockEntityUpdate {
    std::int32_t x;
    std::int32_t y;
    std::int32_t z;
    WorldBlockEntity entity;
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
    std::vector<std::uint16_t> biomes;
    bool column_biomes = false;
    WorldLighting lighting;
    std::map<std::size_t, WorldBlockEntity> block_entities;
    std::uint64_t evidence_sequence = 0;

    std::size_t bytes() const;
};

struct WorldBlockUpdate {
    std::int32_t x;
    std::int32_t y;
    std::int32_t z;
    std::uint16_t state;
};

std::optional<std::string> decode_world_name(const StructuredPacket& packet, std::span<const std::byte> payload, const ChunkPacketLayout& layout, std::size_t maximum_bytes = 256);
std::expected<WorldRegistryData, std::string> decode_world_registry_codec(std::span<const std::byte> payload, bool named = false, bool fixed_height = false, bool sparse_biomes = false, std::span<const std::uint16_t> fixed_biome_ids = {});
std::expected<WorldDimension, std::string> decode_world_inline_dimension(std::span<const std::byte> payload, bool fixed_height = false);
std::expected<std::vector<WorldDimension>, std::string> decode_world_dimensions(std::span<const std::byte> payload);
std::expected<std::optional<std::uint32_t>, std::string> decode_world_biome_count(std::span<const std::byte> payload);

bool world_air(std::uint16_t state, const ChunkPacketLayout& layout);
std::expected<WorldChunk, std::string> decode_chunk_packet(std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<std::uint32_t> biome_count = {}, const WorldChunk* previous = nullptr, std::span<const std::uint16_t> biome_ids = {});
std::expected<std::vector<WorldChunk>, std::string> decode_bulk_chunk_packet(std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout);
std::expected<WorldLightUpdate, std::string> decode_world_light_packet(std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout);
std::expected<std::vector<WorldBiomeUpdate>, std::string> decode_world_biomes(std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<std::uint32_t> biome_count);
std::expected<WorldBlockEntityUpdate, std::string> decode_world_block_entity(std::span<const std::byte> payload, const ChunkPacketLayout& layout);
std::expected<void, std::string> validate_world_light_packet(std::span<const std::byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout);
std::expected<std::vector<WorldBlockUpdate>, std::string> decode_world_block_updates(std::span<const std::byte> payload, bool section, const ChunkPacketLayout& layout);

}
