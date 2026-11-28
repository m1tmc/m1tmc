// SPDX-License-Identifier: MPL-2.0

#include "protocol/ChunkPacketDecoder.hpp"

#include "protocol/WorldPacketReader.hpp"

#include <algorithm>
#include <set>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::size_t;
using std::span;
using std::string;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::vector;

namespace {

using world_packet::maximum_world_packet_bytes;
using world_packet::read_integer;
using world_packet::read_nbt;
using world_packet::nbt_member;
using world_packet::read_registry_name;
using world_packet::read_dimension_integer;
using world_packet::supported_dimension_bounds;

string read_identifier(PacketReader& input) {
    const auto value = input.read_string(256);

    if (!value || value->empty() || value->find_first_of("\0\r\n", 0, 3) != string::npos) {
        throw std::runtime_error("Invalid world registry identifier");
    }

    return *value;
}

vector<const PacketField*> registry_entries(const PacketField& codec, const string& name, size_t maximum, span<const byte> payload, bool sparse = false) {
    const auto& registry = nbt_member(codec, name, NBT_TAG_COMPOUND);

    if (read_registry_name(registry, "type", payload) != name) {
        throw std::runtime_error("World registry type disagrees with its key");
    }

    const auto& list = nbt_member(registry, "value", NBT_TAG_LIST);

    if (
        list.children.size() < 2 ||
        list.children[0].integer != NBT_TAG_COMPOUND ||
        !list.children[1].integer ||
        *list.children[1].integer <= 0 ||
        static_cast<uint64_t>(*list.children[1].integer) > maximum ||
        list.children.size() != static_cast<size_t>(*list.children[1].integer) + 2
    ) {
        throw std::runtime_error("Invalid world registry entry list");
    }

    vector<const PacketField*> entries(sparse ? maximum : list.children.size() - 2, nullptr);
    std::set<string> names;

    for (size_t index = 2; index < list.children.size(); ++index) {
        const auto& entry = list.children[index];
        const auto id = nbt_member(entry, "id", NBT_TAG_INT).integer;

        if (
            !id ||
            *id < 0 ||
            static_cast<uint64_t>(*id) >= entries.size() ||
            entries[*id] ||
            !names.insert(read_registry_name(entry, "name", payload)).second
        ) {
            throw std::runtime_error("Invalid, duplicate or sparse world registry identity");
        }

        static_cast<void>(nbt_member(entry, "element", NBT_TAG_COMPOUND));
        entries[*id] = &entry;
    }

    if (sparse) {
        std::erase(entries, nullptr);
    }

    return entries;
}

}

std::optional<string> decode_world_name(const StructuredPacket& packet, span<const byte> payload, const ChunkPacketLayout& layout, size_t maximum_bytes) {
    if (packet.status != StructuredDecodeStatus::Complete) {
        return {};
    }

    const auto identity = find_packet_field(packet.fields, layout.numeric_dimension ? "dimension" : layout.registry_codec ? "worldName" : "worldState.name");

    if (!identity) {
        return {};
    }

    const auto& field = **identity;

    if (layout.numeric_dimension) {
        if (!field.integer || *field.integer < -1 || *field.integer > 1) {
            return {};
        }

        return "Dimension " + std::to_string(*field.integer);
    }

    if (
        !field.encoding ||
        field.encoding->kind != "string" ||
        field.offset > payload.size() ||
        field.length > payload.size() - field.offset
    ) {
        return {};
    }

    PacketReader input{payload.subspan(field.offset, field.length)};
    const auto name = input.read_string(maximum_bytes);

    return name && !input.has_remaining_data() ? std::optional<string>{*name} : std::nullopt;
}

std::expected<WorldRegistryData, string> decode_world_registry_codec(span<const byte> payload, bool named, bool fixed_height, bool sparse_biomes, span<const uint16_t> fixed_biome_ids) {
    try {
        const auto decoded = decode_nbt_structure(payload, {131072, 32, 65536, maximum_world_packet_bytes}, named);

        if (
            decoded.status != StructuredDecodeStatus::Complete ||
            decoded.consumed != payload.size() ||
            decoded.fields.empty() ||
            decoded.fields.front().integer != NBT_TAG_COMPOUND
        ) {
            throw std::runtime_error("Malformed or oversized world registry codec");
        }

        const auto& codec = decoded.fields.front().children.back();
        WorldRegistryData result;

        if (!fixed_biome_ids.empty()) {
            const auto& list = nbt_member(codec, "dimension", NBT_TAG_LIST);

            if (
                list.children.size() < 3 ||
                list.children[0].integer != NBT_TAG_COMPOUND ||
                !list.children[1].integer ||
                *list.children[1].integer <= 0 ||
                *list.children[1].integer > 64 ||
                list.children.size() != static_cast<size_t>(*list.children[1].integer) + 2
            ) {
                throw std::runtime_error("Invalid historical dimension registry list");
            }

            std::set<string> names;

            for (size_t index = 2; index < list.children.size(); ++index) {
                const auto& element = list.children[index];
                const auto name = read_registry_name(element, "name", payload);
                const auto logical_height = read_dimension_integer(element, "logical_height");

                if (!names.insert(name).second || logical_height <= 0 || logical_height > 256) {
                    throw std::runtime_error("Invalid historical dimension identity or logical height");
                }

                result.dimensions.push_back({name, 0, 256, true, true});
            }

            result.biome_ids.assign(fixed_biome_ids.begin(), fixed_biome_ids.end());
            result.biome_count = static_cast<uint32_t>(result.biome_ids.size());

            return result;
        }

        for (const auto* entry : registry_entries(codec, "minecraft:dimension_type", 64, payload)) {
            WorldDimension dimension;
            dimension.name = read_registry_name(*entry, "name", payload);
            const auto& element = nbt_member(*entry, "element", NBT_TAG_COMPOUND);
            dimension.min_y = fixed_height ? 0 : read_dimension_integer(element, "min_y");
            dimension.height = fixed_height ? 256 : read_dimension_integer(element, "height");

            if (fixed_height) {
                const auto logical_height = read_dimension_integer(element, "logical_height");

                if (logical_height <= 0 || logical_height > 256) {
                    throw std::runtime_error("Invalid historical dimension logical height");
                }
            }

            dimension.transmitted = true;
            dimension.available = supported_dimension_bounds(dimension);
            result.dimensions.push_back(std::move(dimension));
        }

        for (const auto* entry : registry_entries(codec, "minecraft:worldgen/biome", 65536, payload, sparse_biomes)) {
            const auto id = static_cast<uint16_t>(*nbt_member(*entry, "id", NBT_TAG_INT).integer);
            result.biome_ids.push_back(id);
        }

        result.biome_count = static_cast<uint32_t>(result.biome_ids.size());

        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<WorldDimension, string> decode_world_inline_dimension(span<const byte> payload, bool fixed_height) {
    try {
        PacketReader input(payload);
        const auto decoded = read_nbt(input, true);

        if (input.has_remaining_data() || decoded.fields.front().integer != NBT_TAG_COMPOUND) {
            throw std::runtime_error("Invalid inline dimension compound");
        }

        WorldDimension result;
        const auto& compound = decoded.fields.front().children.back();
        result.min_y = fixed_height ? 0 : read_dimension_integer(compound, "min_y");
        result.height = fixed_height ? 256 : read_dimension_integer(compound, "height");

        if (fixed_height) {
            const auto logical_height = read_dimension_integer(compound, "logical_height");

            if (logical_height <= 0 || logical_height > 256) {
                throw std::runtime_error("Invalid historical dimension logical height");
            }
        }

        result.transmitted = true;
        result.available = supported_dimension_bounds(result);

        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldDimension>, string> decode_world_dimensions(span<const byte> payload) {
    try {
        if (payload.size() > maximum_world_packet_bytes) {
            throw std::runtime_error("Dimension registry exceeds the world packet limit");
        }

        PacketReader input(payload);

        if (read_identifier(input) != "minecraft:dimension_type") {
            return vector<WorldDimension>{};
        }

        const auto count = read_integer(input, 64);

        if (count == 0) {
            throw std::runtime_error("Empty dimension registry");
        }

        vector<WorldDimension> result;
        std::set<string> names;

        for (int32_t index = 0; index < count; ++index) {
            WorldDimension dimension;
            dimension.name = read_identifier(input);

            if (!names.insert(dimension.name).second) {
                throw std::runtime_error("Duplicate dimension registry identity");
            }

            const auto available = input.read_boolean();

            if (!available) {
                throw std::runtime_error("Invalid dimension registry presence flag");
            }

            if (*available) {
                dimension.transmitted = true;
                const auto fields = read_nbt(input);
                dimension.min_y = read_dimension_integer(fields.fields.front().children.back(), "min_y");
                dimension.height = read_dimension_integer(fields.fields.front().children.back(), "height");
                dimension.available = supported_dimension_bounds(dimension);
            }

            result.push_back(std::move(dimension));
        }

        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing dimension registry data");
        }

        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<std::optional<uint32_t>, string> decode_world_biome_count(span<const byte> payload) {
    try {
        if (payload.size() > maximum_world_packet_bytes) {
            throw std::runtime_error("Biome registry exceeds the world packet limit");
        }

        PacketReader input(payload);

        if (read_identifier(input) != "minecraft:worldgen/biome") {
            return std::optional<uint32_t>{};
        }

        const auto count = read_integer(input, 65536);

        if (count == 0) {
            throw std::runtime_error("Empty biome registry");
        }

        std::set<string> names;

        for (int32_t index = 0; index < count; ++index) {
            if (!names.insert(read_identifier(input)).second) {
                throw std::runtime_error("Duplicate biome registry identity");
            }

            const auto available = input.read_boolean();

            if (!available) {
                throw std::runtime_error("Invalid biome registry presence flag");
            }

            if (*available && read_nbt(input).fields.front().integer != NBT_TAG_COMPOUND) {
                throw std::runtime_error("Invalid biome registry NBT root");
            }
        }

        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing biome registry data");
        }

        return std::optional<uint32_t>{static_cast<uint32_t>(count)};
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

}
