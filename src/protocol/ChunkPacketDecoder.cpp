// SPDX-License-Identifier: MPL-2.0

#include "protocol/ChunkPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "codec/MinecraftCompression.hpp"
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

string registry_name(const PacketField& compound, const string& key, span<const byte> payload, bool namespaced = true) {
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
    if (!namespaced) {
        if (input.has_remaining_data() || value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:./-") != string::npos) {
            throw std::runtime_error("Invalid historical block entity identifier");
        }
        return value;
    }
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

uint64_t spanning_value(const vector<uint64_t>& words, size_t index, unsigned int bits) {
    const auto offset = index * bits;
    const auto word = offset / 64;
    const auto shift = offset % 64;
    auto value = words[word] >> shift;
    if (shift + bits > 64) {
        value |= words[word + 1] << (64 - shift);
    }
    return value & ((uint64_t{1} << bits) - 1);
}

void nbt_heightmaps(PacketReader& input, const WorldDimension& dimension, bool named, bool validate, bool spanning) {
    const auto payload = input.remaining();
    const auto decoded = nbt(input, named);
    if (decoded.fields.front().integer != NBT_TAG_COMPOUND) {
        throw std::runtime_error("Invalid heightmap NBT root");
    }
    if (!validate) {
        return;
    }
    const auto bits = std::bit_width(static_cast<unsigned int>(dimension.height));
    const auto per_long = 64u / bits;
    const auto expected = spanning ? (256 * bits + 63) / 64 : (256 + per_long - 1) / per_long;
    std::set<string> names;
    for (const auto& tag : decoded.fields.front().children.back().children) {
        if (tag.integer == NBT_TAG_END) {
            continue;
        }
        if (tag.integer != NBT_TAG_LONG_ARRAY || tag.children.size() != 3 || !names.insert(tag.children[1].value).second) {
            throw std::runtime_error("Invalid or duplicate heightmap array");
        }
        const auto& value = tag.children.back();
        PacketReader words(payload.subspan(value.offset, value.length));
        if (fixed(words, 4) != expected) {
            throw std::runtime_error("Heightmap length disagrees with dimension height");
        }
        if (spanning) {
            vector<uint64_t> packed;
            packed.reserve(expected);
            for (unsigned int word = 0; word < expected; ++word) {
                packed.push_back(fixed(words, 8));
            }
            for (size_t index = 0; index < 256; ++index) {
                if (spanning_value(packed, index, bits) > static_cast<uint64_t>(dimension.height)) {
                    throw std::runtime_error("Heightmap value exceeds dimension bounds");
                }
            }
            continue;
        }
        for (unsigned int word = 0; word < expected; ++word) {
            const auto packed = fixed(words, 8);
            for (unsigned int slot = 0; slot < per_long && word * per_long + slot < 256; ++slot) {
                if (((packed >> (slot * bits)) & ((uint64_t{1} << bits) - 1)) > static_cast<uint64_t>(dimension.height)) {
                    throw std::runtime_error("Heightmap value exceeds dimension bounds");
                }
            }
        }
    }
}

void packed_heightmaps(PacketReader& input, const WorldDimension& dimension) {
    constexpr int32_t heightmap_types = 6;
    constexpr size_t columns = 256;
    const auto count = integer(input, heightmap_types);
    std::set<int32_t> kinds;
    const auto bits = std::bit_width(static_cast<unsigned int>(dimension.height));
    const size_t per_long = 64 / bits;
    const size_t expected = (columns + per_long - 1) / per_long;
    for (int32_t index = 0; index < count; ++index) {
        if (!kinds.insert(integer(input, heightmap_types - 1)).second || integer(input, columns) != static_cast<int32_t>(expected)) {
            throw std::runtime_error("Invalid heightmap type or packed length");
        }
        for (size_t word = 0; word < expected; ++word) {
            const auto packed = fixed(input, 8);
            for (size_t slot = 0; slot < per_long && word * per_long + slot < columns; ++slot) {
                if (((packed >> (slot * bits)) & ((uint64_t{1} << bits) - 1)) > static_cast<uint64_t>(dimension.height)) {
                    throw std::runtime_error("Heightmap value exceeds dimension bounds");
                }
            }
        }
    }
}

vector<const PacketField*> registry_entries(const PacketField& codec, const string& name, size_t maximum, span<const byte> payload, bool sparse = false) {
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
    vector<const PacketField*> entries(sparse ? maximum : list.children.size() - 2, nullptr);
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
    if (sparse) {
        std::erase(entries, nullptr);
    }
    return entries;
}

vector<uint16_t> palette(PacketReader& input, size_t count, unsigned int indirect_maximum, bool length, uint16_t maximum, bool single = true,
    bool spanning = false, bool legacy = false) {
    const auto bits = fixed(input, 1);
    if (!single && bits == 0) {
        throw std::runtime_error("Single-valued containers are unavailable in masked chunk sections");
    }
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
    if (legacy && bits > indirect_maximum && integer(input, 256) != 0) {
        throw std::runtime_error("Legacy direct palette must carry an empty palette table");
    }
    const size_t per_long = bits == 0 ? 0 : 64 / bits;
    const size_t longs = bits == 0 ? 0 : spanning ? (count * bits + 63) / 64 : (count + per_long - 1) / per_long;
    if (length && integer(input, 4096) != static_cast<int32_t>(longs)) {
        throw std::runtime_error("Packed palette length does not match its bit width");
    }
    vector<uint16_t> values(count, entries.empty() ? 0 : entries.front());
    if (spanning && bits) {
        vector<uint64_t> words;
        words.reserve(longs);
        for (size_t word = 0; word < longs; ++word) {
            words.push_back(fixed(input, 8));
        }
        for (size_t index = 0; index < count; ++index) {
            const auto value = spanning_value(words, index, static_cast<unsigned int>(bits));
            if ((!entries.empty() && value >= entries.size()) || (entries.empty() && value > maximum)) {
                throw std::runtime_error("Spanning palette contains an invalid index or block state");
            }
            values[index] = entries.empty() ? static_cast<uint16_t>(value) : entries[value];
        }
        return values;
    }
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

void biomes(PacketReader& input, int32_t count, bool variable, span<const uint16_t> identities, size_t width = 4) {
    if (identities.empty()) {
        throw std::runtime_error("Chunk biomes require a verified registry");
    }
    for (int32_t index = 0; index < count; ++index) {
        const auto value = variable ? static_cast<uint64_t>(integer(input, 65535)) : fixed(input, width);
        if (value > 65535 || !std::binary_search(identities.begin(), identities.end(), static_cast<uint16_t>(value))) {
            throw std::runtime_error("Chunk biome ID is absent from the verified registry");
        }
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

constexpr size_t maximum_bulk_chunks = 64;
constexpr size_t maximum_array_bytes = 16 * 1024 * 1024;

struct ArrayChunkHeader {
    int32_t x;
    int32_t z;
    uint16_t mask;
    uint16_t additional;
    bool full;
};

ArrayChunkHeader array_header(PacketReader& input, bool old, bool bulk) {
    const auto x = signed_bits(fixed(input, 4), 32);
    const auto z = signed_bits(fixed(input, 4), 32);
    bool full = true;
    if (!bulk) {
        const auto flag = input.read_boolean();
        if (!flag) {
            throw std::runtime_error("Invalid array chunk completeness flag");
        }
        full = *flag;
    }
    const auto mask = static_cast<uint16_t>(fixed(input, 2));
    const auto additional = old ? static_cast<uint16_t>(fixed(input, 2)) : uint16_t{0};
    if (x < -2097152 || x > 2097151 || z < -2097152 || z > 2097151 || (additional & ~mask)) {
        throw std::runtime_error("Invalid array chunk coordinates or additional section mask");
    }
    return {x, z, mask, additional, full};
}

size_t array_size(const ArrayChunkHeader& header, bool old, bool sky) {
    const auto sections = static_cast<size_t>(std::popcount(header.mask));
    return sections * ((old ? 8192 : 10240) + (sky ? 2048 : 0)) +
        static_cast<size_t>(std::popcount(header.additional)) * 2048 + (header.full ? 256 : 0);
}

WorldChunk array_chunk(span<const byte> payload, const ArrayChunkHeader& header, const WorldDimension& dimension,
    bool old, bool sky, bool unload, const WorldChunk* previous) {
    if (!dimension.available || dimension.min_y != 0 || dimension.height != 256) {
        throw std::runtime_error("Array chunks require observed protocol-defined dimension bounds");
    }
    WorldChunk chunk;
    chunk.x = header.x;
    chunk.z = header.z;
    chunk.min_y = 0;
    chunk.height = 256;
    PacketReader input(payload);
    if (unload) {
        if (!payload.empty() && payload.size() != 256) {
            throw std::runtime_error("Invalid empty-column unload payload");
        }
        chunk.status = WorldChunkStatus::Unloaded;
        return chunk;
    }
    if (payload.size() != array_size(header, old, sky)) {
        throw std::runtime_error("Array chunk length disagrees with its masks and lighting flag");
    }
    if (!header.full && (!previous || previous->status != WorldChunkStatus::Decoded || previous->x != header.x || previous->z != header.z ||
            previous->min_y != 0 || previous->height != 256 || previous->blocks.size() != 65536)) {
        throw std::runtime_error("Partial array chunk requires a complete observed column");
    }
    chunk.blocks = header.full ? vector<uint16_t>(65536, 0) : previous->blocks;
    for (size_t section = 0; section < 16; ++section) {
        if (!(header.mask & (1u << section))) {
            continue;
        }
        for (size_t block = 0; block < 4096; ++block) {
            const auto low = fixed(input, 1);
            chunk.blocks[section * 4096 + block] = old ? static_cast<uint16_t>(low << 4)
                : static_cast<uint16_t>(low | (fixed(input, 1) << 8));
        }
    }
    if (old) {
        for (size_t section = 0; section < 16; ++section) {
            if (!(header.mask & (1u << section))) {
                continue;
            }
            for (size_t pair = 0; pair < 2048; ++pair) {
                const auto metadata = fixed(input, 1);
                chunk.blocks[section * 4096 + pair * 2] |= metadata & 15;
                chunk.blocks[section * 4096 + pair * 2 + 1] |= metadata >> 4;
            }
        }
    }
    take(input, static_cast<size_t>(std::popcount(header.mask)) * 2048 * (sky ? 2 : 1));
    if (old) {
        for (size_t section = 0; section < 16; ++section) {
            if (!(header.additional & (1u << section))) {
                continue;
            }
            for (size_t pair = 0; pair < 2048; ++pair) {
                const auto high = fixed(input, 1);
                chunk.blocks[section * 4096 + pair * 2] |= (high & 15) << 12;
                chunk.blocks[section * 4096 + pair * 2 + 1] |= (high >> 4) << 12;
            }
        }
    }
    if (header.full) {
        take(input, 256);
    }
    if (input.has_remaining_data()) {
        throw std::runtime_error("Trailing array chunk bytes");
    }
    chunk.status = WorldChunkStatus::Decoded;
    return chunk;
}

WorldChunk single_array_chunk(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout,
    const WorldChunk* previous) {
    if (!dimension.skylight.has_value()) {
        throw std::runtime_error("Array chunk requires an observed lighting environment");
    }
    PacketReader input(payload);
    const bool old = layout.sections == ChunkSectionLayout::LegacyArrays17;
    const auto header = array_header(input, old, false);
    const bool unload = header.full && header.mask == 0;
    const auto size = old ? fixed(input, 4) : static_cast<uint64_t>(integer(input, 2 * 1024 * 1024));
    if (size > 2 * 1024 * 1024) {
        throw std::runtime_error("Array chunk payload exceeds the observation limit");
    }
    auto data = take(input, static_cast<size_t>(size));
    if (input.has_remaining_data()) {
        throw std::runtime_error("Trailing single array chunk packet bytes");
    }
    vector<byte> inflated;
    if (old) {
        const auto expected = array_size(header, true, *dimension.skylight);
        auto decoded = decompress_zlib_payload(data, unload ? std::nullopt : std::optional<size_t>{expected}, unload ? 256 : maximum_array_bytes);
        if (!decoded) {
            throw std::runtime_error("Invalid, truncated or oversized chunk zlib stream");
        }
        inflated = std::move(*decoded);
        data = inflated;
    }
    return array_chunk(data, header, dimension, old, *dimension.skylight, unload, previous);
}

}

size_t WorldMesh::bytes() const {
    return sizeof(WorldMesh) + faces.capacity() * sizeof(WorldFace);
}

size_t WorldChunk::bytes() const {
    return sizeof(WorldChunk) + blocks.capacity() * sizeof(uint16_t);
}

bool world_air(uint16_t state, const ChunkPacketLayout& layout) {
    if (layout.legacy_numeric_states()) {
        return (state >> 4) == 0;
    }
    return state == 0 || state == layout.void_air || state == layout.cave_air;
}

std::optional<string> decode_world_name(const StructuredPacket& packet, span<const byte> payload,
    const ChunkPacketLayout& layout, size_t maximum_bytes) {
    if (packet.status != StructuredDecodeStatus::Complete) {
        return {};
    }
    const auto identity = find_packet_field(packet.fields,
        layout.numeric_dimension ? "dimension" : layout.registry_codec ? "worldName" : "worldState.name");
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
    if (!field.encoding || field.encoding->kind != "string" || field.offset > payload.size() || field.length > payload.size() - field.offset) {
        return {};
    }
    PacketReader input{payload.subspan(field.offset, field.length)};
    const auto name = input.read_string(maximum_bytes);
    return name && !input.has_remaining_data() ? std::optional<string>{*name} : std::nullopt;
}

std::expected<WorldRegistryData, string> decode_world_registry_codec(span<const byte> payload, bool named, bool fixed_height, bool sparse_biomes,
    span<const uint16_t> fixed_biome_ids) {
    try {
        const auto decoded = decode_nbt_structure(payload, {131072, 32, 65536, 2 * 1024 * 1024}, named);
        if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed != payload.size() ||
            decoded.fields.empty() || decoded.fields.front().integer != NBT_TAG_COMPOUND) {
            throw std::runtime_error("Malformed or oversized world registry codec");
        }
        const auto& codec = decoded.fields.front().children.back();
        WorldRegistryData result;
        if (!fixed_biome_ids.empty()) {
            const auto& list = nbt_member(codec, "dimension", NBT_TAG_LIST);
            if (list.children.size() < 3 || list.children[0].integer != NBT_TAG_COMPOUND || !list.children[1].integer ||
                *list.children[1].integer <= 0 || *list.children[1].integer > 64 ||
                list.children.size() != static_cast<size_t>(*list.children[1].integer) + 2) {
                throw std::runtime_error("Invalid historical dimension registry list");
            }
            std::set<string> names;
            for (size_t index = 2; index < list.children.size(); ++index) {
                const auto& element = list.children[index];
                const auto name = registry_name(element, "name", payload);
                const auto logical_height = dimension_integer(element, "logical_height");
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
            dimension.name = registry_name(*entry, "name", payload);
            const auto& element = nbt_member(*entry, "element", NBT_TAG_COMPOUND);
            dimension.min_y = fixed_height ? 0 : dimension_integer(element, "min_y");
            dimension.height = fixed_height ? 256 : dimension_integer(element, "height");
            if (fixed_height) {
                const auto logical_height = dimension_integer(element, "logical_height");
                if (logical_height <= 0 || logical_height > 256) {
                    throw std::runtime_error("Invalid historical dimension logical height");
                }
            }
            dimension.transmitted = true;
            dimension.available = supported_bounds(dimension);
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
        const auto decoded = nbt(input, true);
        if (input.has_remaining_data() || decoded.fields.front().integer != NBT_TAG_COMPOUND) {
            throw std::runtime_error("Invalid inline dimension compound");
        }
        WorldDimension result;
        const auto& compound = decoded.fields.front().children.back();
        result.min_y = fixed_height ? 0 : dimension_integer(compound, "min_y");
        result.height = fixed_height ? 256 : dimension_integer(compound, "height");
        if (fixed_height) {
            const auto logical_height = dimension_integer(compound, "logical_height");
            if (logical_height <= 0 || logical_height > 256) {
                throw std::runtime_error("Invalid historical dimension logical height");
            }
        }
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
    span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<uint32_t> biome_count,
    const WorldChunk* previous, span<const uint16_t> biome_ids) {
    try {
        if (!dimension.available || !supported_bounds(dimension) || payload.size() > 2 * 1024 * 1024) {
            throw std::runtime_error("Chunk requires observed dimension bounds within the 512-block height limit");
        }
        if (biome_count && (*biome_count == 0 || *biome_count > 65536)) {
            throw std::runtime_error("Invalid observed biome registry size");
        }
        const auto section_layout = layout.sections;
        if (section_layout == ChunkSectionLayout::LegacyArrays17 || section_layout == ChunkSectionLayout::LegacyArrays18) {
            return single_array_chunk(payload, dimension, layout, previous);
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
        const auto section_count = chunk.height / 16;
        const auto block_count = static_cast<size_t>(chunk.height) * 256;
        const bool continuous = section_layout == ChunkSectionLayout::Continuous;
        const bool legacy_embedded_light = section_layout == ChunkSectionLayout::LegacyEmbeddedLight;
        const bool embedded_light = legacy_embedded_light || section_layout == ChunkSectionLayout::FlattenedEmbeddedLight;
        const bool biomes_2d = embedded_light || section_layout == ChunkSectionLayout::Flattened2DBiomes;
        if (embedded_light && !dimension.skylight.has_value()) {
            throw std::runtime_error("Embedded chunk lighting requires an observed dimension with known skylight semantics");
        }
        bool full = true;
        uint64_t section_mask = (uint64_t{1} << section_count) - 1;
        if (section_layout == ChunkSectionLayout::MaskedBitSet) {
            const auto words = integer(input, 1);
            section_mask = words ? fixed(input, 8) : 0;
        } else if (!continuous) {
            const auto flag = input.read_boolean();
            if (!flag) {
                throw std::runtime_error("Invalid full chunk flag");
            }
            full = *flag;
            if (section_layout == ChunkSectionLayout::MaskedFixedBiomes && !input.read_boolean()) {
                throw std::runtime_error("Invalid ignore-old-data flag");
            }
            section_mask = integer(input, 65535);
        }
        if (section_mask >> section_count) {
            throw std::runtime_error("Chunk section mask exceeds dimension bounds");
        }
        if (!full && (!previous || previous->status != WorldChunkStatus::Decoded || previous->x != chunk.x || previous->z != chunk.z ||
                     previous->min_y != chunk.min_y || previous->height != chunk.height || previous->blocks.size() != block_count)) {
            throw std::runtime_error("Partial chunk requires a complete observed column");
        }
        if (layout.nbt_heightmaps) {
            nbt_heightmaps(input, dimension, layout.named_nbt, !continuous, layout.spanning);
        } else if (!embedded_light) {
            packed_heightmaps(input, dimension);
        }
        if (!continuous && full && !biomes_2d) {
            const auto expected = dimension.height * 4;
            const bool fixed_biomes = section_layout == ChunkSectionLayout::MaskedFixedBiomes || section_layout == ChunkSectionLayout::Flattened3DBiomes;
            if ((!fixed_biomes && integer(input, 2048) != expected) || !biome_count || biome_ids.empty() || biome_ids.size() != *biome_count) {
                throw std::runtime_error("Chunk biome array requires matching dimension and registry data");
            }
            biomes(input, expected, !fixed_biomes, biome_ids);
        }
        const auto size = integer(input, 2 * 1024 * 1024);
        PacketReader sections(take(input, size));
        chunk.blocks = full ? vector<uint16_t>(block_count, 0) : previous->blocks;
        for (int32_t section = 0; section < section_count; ++section) {
            if (!(section_mask & (uint64_t{1} << section))) {
                continue;
            }
            const auto non_air = embedded_light ? 0 : fixed(sections, 2);
            if (non_air > 4096) {
                throw std::runtime_error("Invalid section block count");
            }
            if (layout.fluid_count && fixed(sections, 2) > non_air) {
                throw std::runtime_error("Invalid section fluid count");
            }
            const auto blocks = palette(sections, 4096, 8, layout.packed_length, layout.maximum_state, continuous, layout.spanning, legacy_embedded_light);
            if (!embedded_light) {
                const auto counted = std::count_if(blocks.begin(), blocks.end(), [&](uint16_t state) { return !world_air(state, layout); });
                if (non_air != static_cast<uint64_t>(counted)) {
                    throw std::runtime_error("Section block count disagrees with its palette");
                }
            }
            std::copy(blocks.begin(), blocks.end(), chunk.blocks.begin() + section * 4096);
            if (continuous) {
                palette(sections, 64, 3, layout.packed_length, biome_count ? static_cast<uint16_t>(*biome_count - 1) : 65535);
            } else if (embedded_light) {
                take(sections, 2048);
                if (*dimension.skylight) {
                    take(sections, 2048);
                }
            }
        }
        if (full && biomes_2d) {
            biomes(sections, 256, false, biome_ids, legacy_embedded_light ? 1 : 4);
        }
        if (sections.has_remaining_data()) {
            throw std::runtime_error("Trailing chunk section bytes");
        }
        const auto entities = layout.block_entity_array ? integer(input, 1024) : 0;
        for (int32_t index = 0; index < entities; ++index) {
            if (!continuous) {
                const auto entity_payload = input.remaining();
                const auto entity = nbt(input, true);
                if (entity.fields.front().integer != NBT_TAG_COMPOUND) {
                    throw std::runtime_error("Invalid historical block entity root");
                }
                const auto& compound = entity.fields.front().children.back();
                const auto x = dimension_integer(compound, "x");
                const auto y = dimension_integer(compound, "y");
                const auto z = dimension_integer(compound, "z");
                registry_name(compound, "id", entity_payload, !legacy_embedded_light);
                if (x < chunk.x * 16 || x >= chunk.x * 16 + 16 || z < chunk.z * 16 || z >= chunk.z * 16 + 16 ||
                    y < dimension.min_y || y >= dimension.min_y + dimension.height) {
                    throw std::runtime_error("Block entity outside chunk bounds");
                }
                continue;
            }
            fixed(input, 1);
            const auto y = signed_bits(fixed(input, 2), 16);
            if (y < dimension.min_y || y >= dimension.min_y + dimension.height) {
                throw std::runtime_error("Block entity outside dimension bounds");
            }
            integer(input, 65535);
            nbt(input, layout.named_nbt);
        }
        if (continuous) {
            if (layout.light_trust_edges && !input.read_boolean()) {
                throw std::runtime_error("Invalid chunk lighting trust flag");
            }
            vector<uint64_t> masks;
            for (int index = 0; index < 4; ++index) {
                light_masks(input, section_count, masks);
            }
            lights(input, masks[0]);
            lights(input, masks[1]);
        }
        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing chunk packet bytes");
        }
        chunk.status = WorldChunkStatus::Decoded;
        return chunk;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldChunk>, string> decode_bulk_chunk_packet(
    span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout) {
    try {
        const bool compressed_columns = layout.sections == ChunkSectionLayout::LegacyArrays17;
        if ((!compressed_columns && layout.sections != ChunkSectionLayout::LegacyArrays18) || payload.size() > 2 * 1024 * 1024 ||
            !dimension.available || dimension.min_y != 0 || dimension.height != 256) {
            throw std::runtime_error("Unsupported or oversized bulk chunk packet");
        }
        PacketReader input(payload);
        size_t count = 0;
        span<const byte> compressed;
        bool skylight;
        if (compressed_columns) {
            count = fixed(input, 2);
            const auto size = fixed(input, 4);
            const auto flag = input.read_boolean();
            if (!flag) {
                throw std::runtime_error("Invalid compressed bulk lighting flag");
            }
            skylight = *flag;
            if (size > 2 * 1024 * 1024) {
                throw std::runtime_error("Bulk zlib payload exceeds the observation limit");
            }
            compressed = take(input, static_cast<size_t>(size));
        } else {
            const auto flag = input.read_boolean();
            if (!flag) {
                throw std::runtime_error("Invalid bulk lighting flag");
            }
            skylight = *flag;
            count = integer(input, maximum_bulk_chunks);
        }
        if (count > maximum_bulk_chunks) {
            throw std::runtime_error("Bulk chunk count exceeds the 64-column limit");
        }
        vector<ArrayChunkHeader> headers;
        headers.reserve(count);
        size_t expected = 0;
        for (size_t index = 0; index < count; ++index) {
            const auto header = array_header(input, compressed_columns, true);
            const auto size = array_size(header, compressed_columns, skylight);
            if (size > maximum_array_bytes - expected) {
                throw std::runtime_error("Bulk inflated data exceeds the observation limit");
            }
            expected += size;
            headers.push_back(header);
        }
        vector<byte> inflated;
        auto data = input.remaining();
        if (compressed_columns) {
            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing compressed bulk metadata");
            }
            auto decoded = decompress_zlib_payload(compressed, expected, maximum_array_bytes);
            if (!decoded) {
                throw std::runtime_error("Invalid, truncated or oversized bulk zlib stream");
            }
            inflated = std::move(*decoded);
            data = inflated;
        }
        if (data.size() != expected) {
            throw std::runtime_error("Bulk data length disagrees with its chunk metadata");
        }
        PacketReader chunks(data);
        vector<WorldChunk> result;
        result.reserve(count);
        for (const auto& header : headers) {
            const auto column = take(chunks, array_size(header, compressed_columns, skylight));
            result.push_back(array_chunk(column, header, dimension, compressed_columns, skylight, false, nullptr));
        }
        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<void, string> validate_world_light_packet(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout) {
    try {
        if (!dimension.available || !supported_bounds(dimension) || layout.sections == ChunkSectionLayout::Continuous ||
            layout.sections == ChunkSectionLayout::FlattenedEmbeddedLight || layout.legacy_numeric_states() ||
            payload.size() > 256 * 1024) {
            throw std::runtime_error("Separate lighting requires a supported masked chunk layout and dimension");
        }
        PacketReader input(payload);
        const auto x = input.read_varint();
        const auto z = input.read_varint();
        if (!x || !z || *x < -2097152 || *x > 2097151 || *z < -2097152 || *z > 2097151 ||
            (layout.light_trust_edges && !input.read_boolean())) {
            throw std::runtime_error("Invalid light packet coordinates or trust flag");
        }
        uint64_t masks[4]{};
        for (auto& mask : masks) {
            if (layout.sections == ChunkSectionLayout::MaskedBitSet) {
                mask = integer(input, 1) ? fixed(input, 8) : 0;
            } else {
                mask = integer(input, (1 << 18) - 1);
            }
            if (mask >> (dimension.height / 16 + 2)) {
                throw std::runtime_error("Light mask exceeds dimension bounds");
            }
        }
        if ((masks[0] & masks[2]) || (masks[1] & masks[3])) {
            throw std::runtime_error("Light data and empty masks overlap");
        }
        for (int kind = 0; kind < 2; ++kind) {
            const auto count = static_cast<int32_t>(std::popcount(masks[kind]));
            if (layout.sections == ChunkSectionLayout::MaskedBitSet && integer(input, 34) != count) {
                throw std::runtime_error("Light array count disagrees with its mask");
            }
            for (int32_t index = 0; index < count; ++index) {
                if (integer(input, 2048) != 2048) {
                    throw std::runtime_error("Invalid separate light array length");
                }
                take(input, 2048);
            }
        }
        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing light packet bytes");
        }
        return {};
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldBlockUpdate>, string> decode_world_block_updates(span<const byte> payload, bool section, const ChunkPacketLayout& layout) {
    try {
        PacketReader input(payload);
        if (layout.sections == ChunkSectionLayout::LegacyArrays17) {
            if (!section) {
                const auto x = signed_bits(fixed(input, 4), 32);
                const auto y = static_cast<int32_t>(fixed(input, 1));
                const auto z = signed_bits(fixed(input, 4), 32);
                const auto block = integer(input, 4095);
                const auto metadata = fixed(input, 1);
                if (x < -33554432 || x > 33554431 || z < -33554432 || z > 33554431 || metadata > 15 || input.has_remaining_data()) {
                    throw std::runtime_error("Invalid split legacy block update");
                }
                return vector<WorldBlockUpdate>{{x, y, z, static_cast<uint16_t>((block << 4) | metadata)}};
            }
            const auto x = signed_bits(fixed(input, 4), 32);
            const auto z = signed_bits(fixed(input, 4), 32);
            const auto count = fixed(input, 2);
            if (x < -2097152 || x > 2097151 || z < -2097152 || z > 2097151 || count > 32767 || fixed(input, 4) != count * 4) {
                throw std::runtime_error("Invalid legacy multi-block coordinates, count or length");
            }
            vector<WorldBlockUpdate> result;
            result.reserve(count);
            for (uint64_t index = 0; index < count; ++index) {
                const auto position = fixed(input, 2);
                const auto state = static_cast<uint16_t>(fixed(input, 2));
                result.push_back({x * 16 + static_cast<int32_t>(position >> 12), static_cast<int32_t>(position & 255),
                    z * 16 + static_cast<int32_t>((position >> 8) & 15), state});
            }
            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing legacy multi-block bytes");
            }
            return result;
        }
        if (section && (layout.sections == ChunkSectionLayout::MaskedFixedBiomes || layout.numeric_dimension)) {
            const auto x = signed_bits(fixed(input, 4), 32);
            const auto z = signed_bits(fixed(input, 4), 32);
            if (x < -2097152 || x > 2097151 || z < -2097152 || z > 2097151) {
                throw std::runtime_error("Block update chunk coordinates exceed the supported range");
            }
            const auto count = integer(input, 65536);
            vector<WorldBlockUpdate> result;
            result.reserve(count);
            for (int32_t index = 0; index < count; ++index) {
                const auto horizontal = fixed(input, 1);
                const auto y = static_cast<int32_t>(fixed(input, 1));
                const auto state = static_cast<uint16_t>(integer(input, layout.maximum_state));
                result.push_back({x * 16 + static_cast<int32_t>(horizontal >> 4), y, z * 16 + static_cast<int32_t>(horizontal & 15), state});
            }
            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing column block update bytes");
            }
            return result;
        }
        const auto packed = fixed(input, 8);
        if (!section && (layout.sections == ChunkSectionLayout::FlattenedEmbeddedLight || layout.legacy_numeric_states())) {
            const auto x = signed_bits(packed >> 38, 26);
            const auto y = signed_bits(packed >> 26, 12);
            const auto z = signed_bits(packed, 26);
            const auto state = static_cast<uint16_t>(integer(input, layout.maximum_state));
            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing historical block update bytes");
            }
            return vector<WorldBlockUpdate>{{x, y, z, state}};
        }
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
