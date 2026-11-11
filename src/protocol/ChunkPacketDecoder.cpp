// SPDX-License-Identifier: MPL-2.0

#include "protocol/ChunkPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <bit>
#include <set>
#include <stdexcept>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::int64_t;
using std::size_t;
using std::span;
using std::string;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::vector;

namespace {

span<const byte> take(PacketReader& input, size_t count) {
    const auto result = input.read_span(count);
    if (!result) {
        throw std::runtime_error("Truncated world packet");
    }
    return *result;
}

uint64_t fixed(PacketReader& input, size_t count) {
    uint64_t value = 0;
    for (auto item : take(input, count)) {
        value = (value << 8) | std::to_integer<unsigned int>(item);
    }
    return value;
}

int32_t integer(PacketReader& input, int32_t maximum) {
    const auto value = input.read_varint();
    if (!value || *value < 0 || *value > maximum) {
        throw std::runtime_error("Invalid world packet length or registry ID");
    }
    return *value;
}

string text(PacketReader& input) {
    const auto value = input.read_string(256);
    if (!value || value->empty() || value->find_first_of("\0\r\n", 0, 3) != string::npos) {
        throw std::runtime_error("Invalid world registry identifier");
    }
    return *value;
}

StructuredPacket nbt(PacketReader& input, bool named = false) {
    const auto decoded = decode_nbt_structure(input.remaining(), {16384, 32, 4096, 2 * 1024 * 1024}, named);
    if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed == 0) {
        throw std::runtime_error("Invalid or oversized world NBT: " + decoded.message);
    }
    take(input, decoded.consumed);
    return decoded;
}

const PacketField& nbt_member(const PacketField& compound, std::string_view name, unsigned int kind) {
    if (compound.type != "NBT Compound") {
        throw std::runtime_error("Expected a world registry NBT compound");
    }
    const PacketField* result = nullptr;
    const auto quoted_name = "\"" + string(name) + "\"";
    for (const auto& tag : compound.children) {
        if (tag.children.size() == 3 && tag.children[1].value == quoted_name) {
            if (result || tag.integer != kind) {
                throw std::runtime_error("Invalid or duplicate world registry field " + string(name));
            }
            result = &tag.children.back();
        }
    }
    if (!result) {
        throw std::runtime_error("World registry field was not transmitted: " + string(name));
    }
    return *result;
}

string registry_name(const PacketField& compound, const string& key, span<const byte> payload) {
    const auto& field = nbt_member(compound, key, NBT_TAG_STRING);
    if (field.offset > payload.size() || field.length > payload.size() - field.offset) {
        throw std::runtime_error("World registry name exceeds its packet");
    }
    PacketReader input(payload.subspan(field.offset, field.length));
    const auto size = input.read_unsigned_short();
    if (!size || *size == 0 || *size > 256) {
        throw std::runtime_error("Invalid world registry name length");
    }
    const auto bytes = take(input, *size);
    const string value(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto separator = value.find(':');
    if (input.has_remaining_data() || separator == string::npos || separator == 0 || separator + 1 == value.size() ||
        separator != value.rfind(':') || value.substr(0, separator).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != string::npos ||
        value.substr(separator + 1).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-") != string::npos) {
        throw std::runtime_error("Invalid world registry identifier");
    }
    return value;
}

int32_t dimension_integer(const PacketField& compound, const string& name) {
    const auto& result = nbt_member(compound, name, NBT_TAG_INT);
    if (!result.integer) {
        throw std::runtime_error("Invalid dimension " + name);
    }
    return static_cast<int32_t>(*result.integer);
}

bool supported_bounds(const WorldDimension& dimension) {
    return dimension.min_y >= -2032 && dimension.min_y <= 2032 && dimension.height > 0 && dimension.height <= 512 &&
        dimension.min_y % 16 == 0 && dimension.height % 16 == 0 && dimension.min_y + dimension.height <= 2032;
}

vector<const PacketField*> registry_entries(const PacketField& codec, const string& name, size_t maximum, span<const byte> payload) {
    const auto& registry = nbt_member(codec, name, NBT_TAG_COMPOUND);
    if (registry_name(registry, "type", payload) != name) {
        throw std::runtime_error("World registry type disagrees with its key");
    }
    const auto& list = nbt_member(registry, "value", NBT_TAG_LIST);
    if (list.children.size() < 2 || list.children[0].integer != NBT_TAG_COMPOUND || !list.children[1].integer ||
        *list.children[1].integer <= 0 || static_cast<uint64_t>(*list.children[1].integer) > maximum ||
        list.children.size() != static_cast<size_t>(*list.children[1].integer) + 2) {
        throw std::runtime_error("Invalid world registry entry list");
    }
    vector<const PacketField*> entries(list.children.size() - 2, nullptr);
    std::set<string> names;
    for (size_t index = 2; index < list.children.size(); ++index) {
        const auto& entry = list.children[index];
        const auto id = nbt_member(entry, "id", NBT_TAG_INT).integer;
        if (!id || *id < 0 || static_cast<uint64_t>(*id) >= entries.size() || entries[*id] ||
            !names.insert(registry_name(entry, "name", payload)).second) {
            throw std::runtime_error("Invalid, duplicate or sparse world registry identity");
        }
        static_cast<void>(nbt_member(entry, "element", NBT_TAG_COMPOUND));
        entries[*id] = &entry;
    }
    return entries;
}

vector<uint16_t> palette(PacketReader& input, size_t count, unsigned int indirect_maximum, bool length, uint16_t maximum) {
    const auto bits = fixed(input, 1);
    vector<uint16_t> entries;
    if (bits == 0) {
        entries.push_back(static_cast<uint16_t>(integer(input, maximum)));
    } else if (bits <= indirect_maximum) {
        if (count == 4096 && bits < 4) {
            throw std::runtime_error("Block palette must use at least four bits");
        }
        const auto size = integer(input, 1 << bits);
        if (size == 0) {
            throw std::runtime_error("Empty indirect palette");
        }
        for (int32_t index = 0; index < size; ++index) {
            entries.push_back(static_cast<uint16_t>(integer(input, maximum)));
        }
    } else if (bits > 16 || (count == 4096 && bits != static_cast<uint64_t>(std::bit_width(maximum)))) {
        throw std::runtime_error("Unsupported direct palette width for this protocol");
    }
    const size_t per_long = bits == 0 ? 0 : 64 / bits;
    const size_t longs = bits == 0 ? 0 : (count + per_long - 1) / per_long;
    if (length && integer(input, 4096) != static_cast<int32_t>(longs)) {
        throw std::runtime_error("Packed palette length does not match its bit width");
    }
    vector<uint16_t> values(count, entries.empty() ? 0 : entries.front());
    for (size_t word = 0; word < longs; ++word) {
        const auto packed = fixed(input, 8);
        for (size_t slot = 0; slot < per_long && word * per_long + slot < count; ++slot) {
            const auto value = (packed >> (slot * bits)) & ((uint64_t{1} << bits) - 1);
            if ((!entries.empty() && value >= entries.size()) || (entries.empty() && value > maximum)) {
                throw std::runtime_error("Packed palette contains an invalid index or block state");
            }
            values[word * per_long + slot] = entries.empty() ? static_cast<uint16_t>(value) : entries[value];
        }
    }
    return values;
}

void light_masks(PacketReader& input, int sections, vector<uint64_t>& masks) {
    const auto count = integer(input, 4);
    uint64_t population = 0;
    for (int index = 0; index < count; ++index) {
        const auto word = fixed(input, 8);
        if (index > 0 || (sections + 2 < 64 && (word >> (sections + 2)))) {
            if (word) {
                throw std::runtime_error("Light mask exceeds the dimension bounds");
            }
        }
        population += std::popcount(word);
    }
    masks.push_back(population);
}

void lights(PacketReader& input, uint64_t population) {
    if (integer(input, 64) != static_cast<int32_t>(population)) {
        throw std::runtime_error("Light array count does not match its mask");
    }
    for (uint64_t index = 0; index < population; ++index) {
        if (integer(input, 2048) != 2048) {
            throw std::runtime_error("Invalid light array length");
        }
        take(input, 2048);
    }
}

int32_t signed_bits(uint64_t value, unsigned int bits) {
    const auto mask = (uint64_t{1} << bits) - 1;
    const auto raw = static_cast<int64_t>(value & mask);
    return static_cast<int32_t>((raw & (int64_t{1} << (bits - 1))) ? raw - (int64_t{1} << bits) : raw);
}

uint64_t variable_long(PacketReader& input) {
    uint64_t result = 0;
    for (unsigned int index = 0; index < 10; ++index) {
        const auto part = fixed(input, 1);
        if (index == 9 && part > 1) {
            throw std::runtime_error("Invalid block update VarLong");
        }
        result |= (part & 127) << (index * 7);
        if (!(part & 128)) {
            return result;
        }
    }
    throw std::runtime_error("Invalid block update VarLong");
}

}

size_t WorldMesh::bytes() const {
    return sizeof(WorldMesh) + faces.capacity() * sizeof(WorldFace);
}

size_t WorldChunk::bytes() const {
    return sizeof(WorldChunk) + blocks.capacity() * sizeof(uint16_t);
}

bool world_air(uint16_t state, const ChunkPacketLayout& layout) {
    return state == 0 || state == layout.void_air || state == layout.cave_air;
}

std::expected<WorldRegistryData, string> decode_world_registry_codec(span<const byte> payload, bool named) {
    try {
        const auto decoded = decode_nbt_structure(payload, {131072, 32, 65536, 2 * 1024 * 1024}, named);
        if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed != payload.size() ||
            decoded.fields.empty() || decoded.fields.front().integer != NBT_TAG_COMPOUND) {
            throw std::runtime_error("Malformed or oversized world registry codec");
        }
        const auto& codec = decoded.fields.front().children.back();
        WorldRegistryData result;
        for (const auto* entry : registry_entries(codec, "minecraft:dimension_type", 64, payload)) {
            WorldDimension dimension;
            dimension.name = registry_name(*entry, "name", payload);
            const auto& element = nbt_member(*entry, "element", NBT_TAG_COMPOUND);
            dimension.min_y = dimension_integer(element, "min_y");
            dimension.height = dimension_integer(element, "height");
            dimension.transmitted = true;
            dimension.available = supported_bounds(dimension);
            result.dimensions.push_back(std::move(dimension));
        }
        result.biome_count = static_cast<uint32_t>(registry_entries(codec, "minecraft:worldgen/biome", 65536, payload).size());
        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<WorldDimension, string> decode_world_inline_dimension(span<const byte> payload) {
    try {
        PacketReader input(payload);
        const auto decoded = nbt(input, true);
        if (input.has_remaining_data() || decoded.fields.front().integer != NBT_TAG_COMPOUND) {
            throw std::runtime_error("Invalid inline dimension compound");
        }
        WorldDimension result;
        const auto& compound = decoded.fields.front().children.back();
        result.min_y = dimension_integer(compound, "min_y");
        result.height = dimension_integer(compound, "height");
        result.transmitted = true;
        result.available = supported_bounds(result);
        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldDimension>, string> decode_world_dimensions(span<const byte> payload) {
    try {
        if (payload.size() > 2 * 1024 * 1024) {
            throw std::runtime_error("Dimension registry exceeds the world packet limit");
        }
        PacketReader input(payload);
        if (text(input) != "minecraft:dimension_type") {
            return vector<WorldDimension>{};
        }
        const auto count = integer(input, 64);
        if (count == 0) {
            throw std::runtime_error("Empty dimension registry");
        }
        vector<WorldDimension> result;
        std::set<string> names;
        for (int32_t index = 0; index < count; ++index) {
            WorldDimension dimension;
            dimension.name = text(input);
            if (!names.insert(dimension.name).second) {
                throw std::runtime_error("Duplicate dimension registry identity");
            }
            const auto available = input.read_boolean();
            if (!available) {
                throw std::runtime_error("Invalid dimension registry presence flag");
            }
            if (*available) {
                dimension.transmitted = true;
                const auto fields = nbt(input);
                dimension.min_y = dimension_integer(fields.fields.front().children.back(), "min_y");
                dimension.height = dimension_integer(fields.fields.front().children.back(), "height");
                dimension.available = supported_bounds(dimension);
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
        if (payload.size() > 2 * 1024 * 1024) {
            throw std::runtime_error("Biome registry exceeds the world packet limit");
        }
        PacketReader input(payload);
        if (text(input) != "minecraft:worldgen/biome") {
            return std::optional<uint32_t>{};
        }
        const auto count = integer(input, 65536);
        if (count == 0) {
            throw std::runtime_error("Empty biome registry");
        }
        std::set<string> names;
        for (int32_t index = 0; index < count; ++index) {
            if (!names.insert(text(input)).second) {
                throw std::runtime_error("Duplicate biome registry identity");
            }
            const auto available = input.read_boolean();
            if (!available) {
                throw std::runtime_error("Invalid biome registry presence flag");
            }
            if (*available && nbt(input).fields.front().integer != NBT_TAG_COMPOUND) {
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

std::expected<WorldChunk, string> decode_chunk_packet(
    span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<uint32_t> biome_count) {
    try {
        if (!dimension.available || dimension.height <= 0 || dimension.height > 512 || dimension.height % 16 || dimension.min_y < -2032 ||
            dimension.min_y > 2032 || dimension.min_y % 16 || dimension.min_y + dimension.height > 2032 || payload.size() > 2 * 1024 * 1024) {
            throw std::runtime_error("Chunk requires observed dimension bounds within the 512-block height limit");
        }
        if (biome_count && (*biome_count == 0 || *biome_count > 65536)) {
            throw std::runtime_error("Invalid observed biome registry size");
        }
        PacketReader input(payload);
        WorldChunk chunk;
        chunk.x = std::bit_cast<int32_t>(static_cast<uint32_t>(fixed(input, 4)));
        chunk.z = std::bit_cast<int32_t>(static_cast<uint32_t>(fixed(input, 4)));
        if (chunk.x < -2097152 || chunk.x > 2097151 || chunk.z < -2097152 || chunk.z > 2097151) {
            throw std::runtime_error("Chunk coordinates exceed the block-position range");
        }
        chunk.min_y = dimension.min_y;
        chunk.height = dimension.height;
        if (layout.nbt_heightmaps) {
            if (nbt(input, layout.named_nbt).fields.front().integer != NBT_TAG_COMPOUND) {
                throw std::runtime_error("Invalid heightmap NBT root");
            }
        } else {
            const auto count = integer(input, 6);
            std::set<int32_t> kinds;
            const auto bits = std::bit_width(static_cast<unsigned int>(dimension.height));
            const size_t per_long = 64 / bits;
            const size_t expected = (256 + per_long - 1) / per_long;
            for (int32_t index = 0; index < count; ++index) {
                if (!kinds.insert(integer(input, 5)).second || integer(input, 256) != static_cast<int32_t>(expected)) {
                    throw std::runtime_error("Invalid heightmap type or packed length");
                }
                for (size_t word = 0; word < expected; ++word) {
                    const auto packed = fixed(input, 8);
                    for (size_t slot = 0; slot < per_long && word * per_long + slot < 256; ++slot) {
                        if (((packed >> (slot * bits)) & ((uint64_t{1} << bits) - 1)) > static_cast<uint64_t>(dimension.height)) {
                            throw std::runtime_error("Heightmap value exceeds dimension bounds");
                        }
                    }
                }
            }
        }
        const auto size = integer(input, 2 * 1024 * 1024);
        PacketReader sections(take(input, size));
        chunk.blocks.reserve(static_cast<size_t>(dimension.height) * 256);
        for (int32_t section = 0; section < dimension.height / 16; ++section) {
            const auto non_air = fixed(sections, 2);
            if (non_air > 4096) {
                throw std::runtime_error("Invalid section block count");
            }
            if (layout.fluid_count && fixed(sections, 2) > non_air) {
                throw std::runtime_error("Invalid section fluid count");
            }
            auto blocks = palette(sections, 4096, 8, layout.packed_length, layout.maximum_state);
            const auto counted = std::count_if(blocks.begin(), blocks.end(), [&](uint16_t state) { return !world_air(state, layout); });
            if (non_air != static_cast<uint64_t>(counted)) {
                throw std::runtime_error("Section block count disagrees with its palette");
            }
            chunk.blocks.insert(chunk.blocks.end(), blocks.begin(), blocks.end());
            palette(sections, 64, 3, layout.packed_length, biome_count ? static_cast<uint16_t>(*biome_count - 1) : 65535);
        }
        if (sections.has_remaining_data()) {
            throw std::runtime_error("Trailing chunk section bytes");
        }
        const auto entities = integer(input, 1024);
        for (int32_t index = 0; index < entities; ++index) {
            fixed(input, 1);
            const auto y = signed_bits(fixed(input, 2), 16);
            if (y < dimension.min_y || y >= dimension.min_y + dimension.height) {
                throw std::runtime_error("Block entity outside dimension bounds");
            }
            integer(input, 65535);
            nbt(input, layout.named_nbt);
        }
        if (layout.light_trust_edges && !input.read_boolean()) {
            throw std::runtime_error("Invalid chunk lighting trust flag");
        }
        vector<uint64_t> masks;
        for (int index = 0; index < 4; ++index) {
            light_masks(input, dimension.height / 16, masks);
        }
        lights(input, masks[0]);
        lights(input, masks[1]);
        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing chunk packet bytes");
        }
        chunk.status = WorldChunkStatus::Decoded;
        return chunk;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldBlockUpdate>, string> decode_world_block_updates(span<const byte> payload, bool section, const ChunkPacketLayout& layout) {
    try {
        PacketReader input(payload);
        const auto packed = fixed(input, 8);
        const auto x = signed_bits(packed >> (section ? 42 : 38), section ? 22 : 26);
        const auto z = signed_bits(packed >> (section ? 20 : 12), section ? 22 : 26);
        const auto y = signed_bits(packed, section ? 20 : 12);
        if (section && layout.section_trust_edges && !input.read_boolean()) {
            throw std::runtime_error("Invalid section update lighting flag");
        }
        const auto count = section ? integer(input, 4096) : 1;
        vector<WorldBlockUpdate> result;
        for (int index = 0; index < count; ++index) {
            const auto record = section ? variable_long(input) : static_cast<uint64_t>(integer(input, layout.maximum_state));
            const auto state = section ? record >> 12 : record;
            if (state > layout.maximum_state || (section && (y < -127 || y > 126))) {
                throw std::runtime_error("Unsupported block state or vertical section coordinate");
            }
            result.push_back({section ? x * 16 + static_cast<int32_t>((record >> 8) & 15) : x, section ? y * 16 + static_cast<int32_t>(record & 15) : y,
                section ? z * 16 + static_cast<int32_t>((record >> 4) & 15) : z, static_cast<uint16_t>(state)});
        }
        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing block update bytes");
        }
        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

}
