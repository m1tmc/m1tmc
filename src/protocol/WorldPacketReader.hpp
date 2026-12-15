// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "codec/PacketReader.hpp"
#include "protocol/ChunkPacketDecoder.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <bit>
#include <stdexcept>

namespace m1tmc::world_packet {

inline constexpr std::size_t maximum_world_packet_bytes = 2 * 1024 * 1024;
inline constexpr std::size_t maximum_bulk_chunks = 64;
inline constexpr std::size_t light_section_bytes = 2048;
inline constexpr std::uint32_t legacy_light_mask = (1 << 18) - 1;

inline std::size_t chunk_array_size(std::uint16_t mask, std::uint16_t additional, bool full, bool separate_metadata, bool skylight) {
    const auto sections = static_cast<std::size_t>(std::popcount(mask));
    const auto section_size = (separate_metadata ? 8192 : 10240) + (skylight ? light_section_bytes : 0);
    return sections * section_size + static_cast<std::size_t>(std::popcount(additional)) * light_section_bytes + (full ? 256 : 0);
}

inline std::span<const std::byte> read_bytes(PacketReader& input, std::size_t count) {
    const auto result = input.read_span(count);

    if (!result) {
        throw std::runtime_error("Truncated world packet");
    }

    return *result;
}

inline std::int32_t read_integer(PacketReader& input, std::int32_t maximum) {
    const auto value = input.read_varint();

    if (!value || *value < 0 || *value > maximum) {
        throw std::runtime_error("Invalid world packet length or registry ID");
    }

    return *value;
}

inline StructuredPacket read_nbt(PacketReader& input, bool named = false) {
    const auto decoded = decode_nbt_structure(input.remaining(), {16384, 32, 4096, maximum_world_packet_bytes}, named);

    if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed == 0) {
        throw std::runtime_error("Invalid or oversized world NBT: " + decoded.message);
    }

    read_bytes(input, decoded.consumed);

    return decoded;
}

inline const PacketField& nbt_member(const PacketField& compound, std::string_view name, unsigned int kind) {
    if (compound.type != "NBT Compound") {
        throw std::runtime_error("Expected a world registry NBT compound");
    }

    const PacketField* result = nullptr;
    const auto quoted_name = "\"" + std::string(name) + "\"";

    for (const auto& tag : compound.children) {
        if (tag.children.size() == 3 && tag.children[1].value == quoted_name) {
            if (result || tag.integer != kind) {
                throw std::runtime_error("Invalid or duplicate world registry field " + std::string(name));
            }

            result = &tag.children.back();
        }
    }

    if (!result) {
        throw std::runtime_error("World registry field was not transmitted: " + std::string(name));
    }

    return *result;
}

inline std::string read_registry_name(const PacketField& compound, const std::string& key, std::span<const std::byte> payload, bool namespaced = true) {
    const auto& field = nbt_member(compound, key, NBT_TAG_STRING);

    if (field.offset > payload.size() || field.length > payload.size() - field.offset) {
        throw std::runtime_error("World registry name exceeds its packet");
    }

    PacketReader input(payload.subspan(field.offset, field.length));
    const auto size = input.read_unsigned_short();

    if (!size || *size == 0 || *size > 256) {
        throw std::runtime_error("Invalid world registry name length");
    }

    const auto bytes = read_bytes(input, *size);
    const std::string value(reinterpret_cast<const char*>(bytes.data()), bytes.size());

    if (!namespaced) {
        if (input.has_remaining_data() || value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:./-") != std::string::npos) {
            throw std::runtime_error("Invalid historical block entity identifier");
        }

        return value;
    }

    const auto separator = value.find(':');

    if (
        input.has_remaining_data() ||
        separator == std::string::npos ||
        separator == 0 ||
        separator + 1 == value.size() ||
        separator != value.rfind(':') ||
        value.substr(0, separator).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string::npos ||
        value.substr(separator + 1).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-") != std::string::npos
    ) {
        throw std::runtime_error("Invalid world registry identifier");
    }

    return value;
}

inline std::int32_t read_dimension_integer(const PacketField& compound, const std::string& name) {
    const auto& result = nbt_member(compound, name, NBT_TAG_INT);

    if (!result.integer) {
        throw std::runtime_error("Invalid dimension " + name);
    }

    return static_cast<std::int32_t>(*result.integer);
}

inline bool supported_dimension_bounds(const WorldDimension& dimension) {
    return dimension.min_y >= -2032 &&
        dimension.min_y <= 2032 &&
        dimension.height > 0 &&
        dimension.height <= 512 &&
        dimension.min_y % 16 == 0 &&
        dimension.height % 16 == 0 &&
        dimension.min_y + dimension.height <= 2032;
}

}
