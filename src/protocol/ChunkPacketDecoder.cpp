// SPDX-License-Identifier: MPL-2.0

#include "protocol/ChunkPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/VarInt.hpp"
#include "protocol/WorldPacketReader.hpp"

#include <algorithm>
#include <array>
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

using world_packet::maximum_world_packet_bytes;
using world_packet::maximum_bulk_chunks;
using world_packet::light_section_bytes;
using world_packet::read_bytes;
using world_packet::read_integer;
using world_packet::read_nbt;
using world_packet::read_registry_name;
using world_packet::read_dimension_integer;
using world_packet::supported_dimension_bounds;

constexpr size_t maximum_array_bytes = 16 * 1024 * 1024;

struct ArrayChunkHeader {
    int32_t x;
    int32_t z;
    uint16_t mask;
    uint16_t additional;
    bool full;
};

uint64_t read_fixed(PacketReader& input, size_t count) {
    uint64_t value = 0;

    for (auto item : read_bytes(input, count)) {
        value = (value << 8) | std::to_integer<unsigned int>(item);
    }

    return value;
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
    const auto decoded = read_nbt(input, named);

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

        if (read_fixed(words, 4) != expected) {
            throw std::runtime_error("Heightmap length disagrees with dimension height");
        }

        if (spanning) {
            vector<uint64_t> packed;
            packed.reserve(expected);

            for (unsigned int word = 0; word < expected; ++word) {
                packed.push_back(read_fixed(words, 8));
            }

            for (size_t index = 0; index < 256; ++index) {
                if (spanning_value(packed, index, bits) > static_cast<uint64_t>(dimension.height)) {
                    throw std::runtime_error("Heightmap value exceeds dimension bounds");
                }
            }

            continue;
        }

        for (unsigned int word = 0; word < expected; ++word) {
            const auto packed = read_fixed(words, 8);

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
    const auto count = read_integer(input, heightmap_types);
    std::set<int32_t> kinds;
    const auto bits = std::bit_width(static_cast<unsigned int>(dimension.height));
    const size_t per_long = 64 / bits;
    const size_t expected = (columns + per_long - 1) / per_long;

    for (int32_t index = 0; index < count; ++index) {
        if (!kinds.insert(read_integer(input, heightmap_types - 1)).second || read_integer(input, columns) != static_cast<int32_t>(expected)) {
            throw std::runtime_error("Invalid heightmap type or packed length");
        }

        for (size_t word = 0; word < expected; ++word) {
            const auto packed = read_fixed(input, 8);

            for (size_t slot = 0; slot < per_long && word * per_long + slot < columns; ++slot) {
                if (((packed >> (slot * bits)) & ((uint64_t{1} << bits) - 1)) > static_cast<uint64_t>(dimension.height)) {
                    throw std::runtime_error("Heightmap value exceeds dimension bounds");
                }
            }
        }
    }
}

vector<uint16_t> decode_palette(PacketReader& input, size_t count, unsigned int indirect_maximum, bool packed_length, uint16_t maximum, bool allow_single = true, bool spanning = false, bool legacy = false) {
    const auto bits = read_fixed(input, 1);

    if (!allow_single && bits == 0) {
        throw std::runtime_error("Single-valued containers are unavailable in masked chunk sections");
    }

    vector<uint16_t> entries;

    if (bits == 0) {
        entries.push_back(static_cast<uint16_t>(read_integer(input, maximum)));
    } else if (bits <= indirect_maximum) {
        if (count == 4096 && bits < 4) {
            throw std::runtime_error("Block palette must use at least four bits");
        }

        const auto size = read_integer(input, 1 << bits);

        if (size == 0) {
            throw std::runtime_error("Empty indirect palette");
        }

        for (int32_t index = 0; index < size; ++index) {
            entries.push_back(static_cast<uint16_t>(read_integer(input, maximum)));
        }
    } else if (bits > 16 || (count == 4096 && bits != static_cast<uint64_t>(std::bit_width(maximum)))) {
        throw std::runtime_error("Unsupported direct palette width for this protocol");
    }

    if (legacy && bits > indirect_maximum && read_integer(input, 256) != 0) {
        throw std::runtime_error("Legacy direct palette must carry an empty palette table");
    }

    const size_t per_long = bits == 0 ? 0 : 64 / bits;
    size_t longs = 0;

    if (bits != 0) {
        longs = spanning ? (count * bits + 63) / 64 : (count + per_long - 1) / per_long;
    }

    if (packed_length && read_integer(input, 4096) != static_cast<int32_t>(longs)) {
        throw std::runtime_error("Packed palette length does not match its bit width");
    }

    vector<uint16_t> values(count, entries.empty() ? 0 : entries.front());

    if (spanning && bits) {
        vector<uint64_t> words;
        words.reserve(longs);

        for (size_t word = 0; word < longs; ++word) {
            words.push_back(read_fixed(input, 8));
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
        const auto packed = read_fixed(input, 8);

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

void read_layer(PacketReader& input, WorldLightLayers& layers, int section) {
    const auto bytes = read_bytes(input, light_section_bytes);
    if (std::all_of(bytes.begin(), bytes.end(), [](byte value) { return value == byte{0}; })) {
        layers[section] = nullptr;
    } else {
        layers[section] = std::make_shared<const vector<byte>>(bytes.begin(), bytes.end());
    }
}

WorldLighting read_lighting(PacketReader& input, int sections, const ChunkPacketLayout& layout) {
    const bool counted = layout.sections == ChunkSectionLayout::Continuous || layout.sections == ChunkSectionLayout::MaskedBitSet;
    std::array<uint64_t, 4> masks{};

    for (auto& mask : masks) {
        if (layout.byte_light_masks) {
            const auto bytes = read_integer(input, 8);
            for (int i = 0; i < bytes; ++i) {
                mask |= read_fixed(input, 1) << (8 * i);
            }
        } else if (counted) {
            mask = read_integer(input, 1) ? read_fixed(input, 8) : 0;
        } else {
            mask = read_integer(input, world_packet::legacy_light_mask);
        }

        if (mask >> (sections + 2)) {
            throw std::runtime_error("Light mask exceeds dimension bounds");
        }
    }

    WorldLighting lighting;
    for (int kind = 0; kind < 2; ++kind) {
        const auto data = masks[kind];
        const auto empty = masks[kind + 2];
        if (data & empty) {
            throw std::runtime_error("Light data and empty masks overlap");
        }
        if (counted && read_integer(input, 34) != std::popcount(data)) {
            throw std::runtime_error("Light array count disagrees with its mask");
        }

        auto& layers = kind == 0 ? lighting.sky : lighting.block;
        for (int index = 0; index < sections + 2; ++index) {
            const auto bit = uint64_t{1} << index;
            if (data & bit) {
                if (read_integer(input, light_section_bytes) != light_section_bytes) {
                    throw std::runtime_error("Invalid light array length");
                }

                if (index == 0 || index == sections + 1) {
                    read_bytes(input, light_section_bytes);
                } else {
                    read_layer(input, layers, index - 1);
                }
            } else if ((empty & bit) && index > 0 && index <= sections) {
                layers[index - 1] = nullptr;
            }
        }
    }

    return lighting;
}

void describe_entity(WorldBlockEntity& value, const StructuredPacket& entity) {
    const auto& root = entity.fields.front();
    if (root.integer == 0) {
        return;
    }
    if (root.integer != NBT_TAG_COMPOUND || root.children.empty()) {
        throw std::runtime_error("Invalid block entity root");
    }

    value.nbt_bytes = entity.consumed;
    const auto& compound = root.children.back();

    for (const auto& tag : compound.children) {
        if (tag.children.size() != 3) {
            continue;
        }

        const auto& key = tag.children[1].value;
        const auto& field = tag.children.back();
        if (key == "\"x\"" || key == "\"y\"" || key == "\"z\"" || key == "\"id\"") {
            continue;
        }

        if (value.summary.size() + key.size() + field.value.size() > 384) {
            value.summary += "...";
            break;
        }

        if (!value.summary.empty()) {
            value.summary += ", ";
        }
        value.summary += key + " = " + field.value;
    }
}

void inherit_sections(WorldChunk& chunk, const WorldChunk& previous, uint64_t mask) {
    chunk.biomes = previous.biomes;
    chunk.column_biomes = previous.column_biomes;
    chunk.lighting = previous.lighting;

    for (const auto& [offset, entity] : previous.block_entities) {
        if (!(mask & (uint64_t{1} << (offset / 4096)))) {
            chunk.block_entities.emplace(offset, entity);
        }
    }
}

void read_biome_palette(PacketReader& input, vector<uint16_t>& target, const ChunkPacketLayout& layout, std::optional<uint32_t> count) {
    const auto values = decode_palette(input, 64, 3, layout.packed_length, count ? static_cast<uint16_t>(*count - 1) : 65535);
    target.insert(target.end(), values.begin(), values.end());
}

void biomes(PacketReader& input, vector<uint16_t>& target, int32_t count, bool variable, span<const uint16_t> identities, size_t width = 4) {
    if (identities.empty()) {
        throw std::runtime_error("Chunk biomes require a verified registry");
    }

    for (int32_t index = 0; index < count; ++index) {
        const auto value = variable ? static_cast<uint64_t>(read_integer(input, 65535)) : read_fixed(input, width);

        if (value > 65535 || !std::binary_search(identities.begin(), identities.end(), static_cast<uint16_t>(value))) {
            throw std::runtime_error("Chunk biome ID is absent from the verified registry");
        }
        target.push_back(static_cast<uint16_t>(value));
    }
}

int32_t signed_bits(uint64_t value, unsigned int bits) {
    const auto mask = (uint64_t{1} << bits) - 1;
    const auto raw = static_cast<int64_t>(value & mask);

    return static_cast<int32_t>((raw & (int64_t{1} << (bits - 1))) ? raw - (int64_t{1} << bits) : raw);
}

uint64_t variable_long(PacketReader& input) {
    const auto decoded = decode_varlong(input.remaining());
    if (!decoded || !*decoded) {
        throw std::runtime_error("Invalid block update VarLong");
    }

    read_bytes(input, (*decoded)->encoded_byte_count);
    return static_cast<uint64_t>((*decoded)->value);
}

ArrayChunkHeader array_header(PacketReader& input, bool separate_metadata, bool bulk) {
    const auto x = signed_bits(read_fixed(input, 4), 32);
    const auto z = signed_bits(read_fixed(input, 4), 32);
    bool full = true;

    if (!bulk) {
        const auto flag = input.read_boolean();

        if (!flag) {
            throw std::runtime_error("Invalid array chunk completeness flag");
        }

        full = *flag;
    }

    const auto mask = static_cast<uint16_t>(read_fixed(input, 2));
    const auto additional = separate_metadata ? static_cast<uint16_t>(read_fixed(input, 2)) : uint16_t{0};

    if (
        x < -2097152 ||
        x > 2097151 ||
        z < -2097152 ||
        z > 2097151 ||
        (additional & ~mask)
    ) {
        throw std::runtime_error("Invalid array chunk coordinates or additional section mask");
    }

    return {x, z, mask, additional, full};
}

size_t array_size(const ArrayChunkHeader& header, bool separate_metadata, bool skylight) {
    return world_packet::chunk_array_size(header.mask, header.additional, header.full, separate_metadata, skylight);
}

WorldChunk array_chunk(span<const byte> payload, const ArrayChunkHeader& header, const WorldDimension& dimension, bool separate_metadata, bool skylight, bool unload, const WorldChunk* previous) {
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

    if (payload.size() != array_size(header, separate_metadata, skylight)) {
        throw std::runtime_error("Array chunk length disagrees with its masks and lighting flag");
    }

    if (!header.full) {
        if (
            !previous ||
            previous->status != WorldChunkStatus::Decoded ||
            previous->x != header.x ||
            previous->z != header.z ||
            previous->min_y != 0 ||
            previous->height != 256 ||
            previous->blocks.size() != 65536
        ) {
            throw std::runtime_error("Partial array chunk requires a complete observed column");
        }
    }

    if (!header.full) {
        inherit_sections(chunk, *previous, header.mask);
    }

    chunk.blocks = header.full ? vector<uint16_t>(65536, 0) : previous->blocks;

    for (size_t section = 0; section < 16; ++section) {
        if (!(header.mask & (1u << section))) {
            continue;
        }

        for (size_t block = 0; block < 4096; ++block) {
            const auto low = read_fixed(input, 1);

            chunk.blocks[section * 4096 + block] = separate_metadata ? static_cast<uint16_t>(low << 4)
                : static_cast<uint16_t>(low | (read_fixed(input, 1) << 8));
        }
    }

    if (separate_metadata) {
        for (size_t section = 0; section < 16; ++section) {
            if (!(header.mask & (1u << section))) {
                continue;
            }

            for (size_t pair = 0; pair < 2048; ++pair) {
                const auto metadata = read_fixed(input, 1);
                chunk.blocks[section * 4096 + pair * 2] |= metadata & 15;
                chunk.blocks[section * 4096 + pair * 2 + 1] |= metadata >> 4;
            }
        }
    }

    for (int kind = 0; kind < (skylight ? 2 : 1); ++kind) {
        for (int section = 0; section < 16; ++section) {
            if (header.mask & (1u << section)) {
                read_layer(input, kind == 0 ? chunk.lighting.block : chunk.lighting.sky, section);
            }
        }
    }

    if (separate_metadata) {
        for (size_t section = 0; section < 16; ++section) {
            if (!(header.additional & (1u << section))) {
                continue;
            }

            for (size_t pair = 0; pair < 2048; ++pair) {
                const auto high = read_fixed(input, 1);
                chunk.blocks[section * 4096 + pair * 2] |= (high & 15) << 12;
                chunk.blocks[section * 4096 + pair * 2 + 1] |= (high >> 4) << 12;
            }
        }
    }

    if (header.full) {
        chunk.column_biomes = true;
        for (auto value : read_bytes(input, 256)) {
            chunk.biomes.push_back(std::to_integer<uint16_t>(value));
        }
    }

    if (input.has_remaining_data()) {
        throw std::runtime_error("Trailing array chunk bytes");
    }

    chunk.status = WorldChunkStatus::Decoded;

    return chunk;
}

WorldChunk single_array_chunk(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, const WorldChunk* previous) {
    if (!dimension.skylight.has_value()) {
        throw std::runtime_error("Array chunk requires an observed lighting environment");
    }

    PacketReader input(payload);
    const bool separate_metadata = layout.sections == ChunkSectionLayout::LegacyArrays17;
    const auto header = array_header(input, separate_metadata, false);
    const bool unload = header.full && header.mask == 0;
    const auto size = separate_metadata ? read_fixed(input, 4) : static_cast<uint64_t>(read_integer(input, maximum_world_packet_bytes));

    if (size > maximum_world_packet_bytes) {
        throw std::runtime_error("Array chunk payload exceeds the observation limit");
    }

    auto data = read_bytes(input, static_cast<size_t>(size));

    if (input.has_remaining_data()) {
        throw std::runtime_error("Trailing single array chunk packet bytes");
    }

    vector<byte> inflated;

    if (separate_metadata) {
        const auto expected = array_size(header, true, *dimension.skylight);
        auto decoded = decompress_zlib_payload(data, unload ? std::nullopt : std::optional<size_t>{expected}, unload ? 256 : maximum_array_bytes);

        if (!decoded) {
            throw std::runtime_error("Invalid, truncated or oversized chunk zlib stream");
        }

        inflated = std::move(*decoded);
        data = inflated;
    }

    return array_chunk(data, header, dimension, separate_metadata, *dimension.skylight, unload, previous);
}

}

size_t WorldMesh::bytes() const {
    return sizeof(WorldMesh) + faces.capacity() * sizeof(WorldFace);
}

size_t WorldLighting::bytes() const {
    size_t result = 0;
    for (const auto* layers : {&sky, &block}) {
        for (const auto& [index, layer] : *layers) {
            result += sizeof(WorldLightLayers::value_type) + 4 * sizeof(void*);
            if (layer) {
                result += sizeof(vector<byte>) + layer->capacity();
            }
        }
    }
    return result;
}

size_t WorldChunk::bytes() const {
    size_t result = sizeof(WorldChunk) + (blocks.capacity() + biomes.capacity()) * sizeof(uint16_t) + lighting.bytes();

    for (const auto& [offset, entity] : block_entities) {
        result += sizeof(decltype(block_entities)::value_type) + 4 * sizeof(void*) + entity.type.capacity() + entity.summary.capacity();
    }
    return result;
}

bool world_air(uint16_t state, const ChunkPacketLayout& layout) {
    if (layout.legacy_numeric_states()) {
        return (state >> 4) == 0;
    }

    return state == 0 || state == layout.void_air || state == layout.cave_air;
}

std::expected<WorldChunk, string> decode_chunk_packet(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<uint32_t> biome_count, const WorldChunk* previous, span<const uint16_t> biome_ids) {
    try {
        if (!dimension.available || !supported_dimension_bounds(dimension) || payload.size() > maximum_world_packet_bytes) {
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
        chunk.x = std::bit_cast<int32_t>(static_cast<uint32_t>(read_fixed(input, 4)));
        chunk.z = std::bit_cast<int32_t>(static_cast<uint32_t>(read_fixed(input, 4)));

        if (
            chunk.x < -2097152 ||
            chunk.x > 2097151 ||
            chunk.z < -2097152 ||
            chunk.z > 2097151
        ) {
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
            const auto words = read_integer(input, 1);
            section_mask = words ? read_fixed(input, 8) : 0;
        } else if (!continuous) {
            const auto flag = input.read_boolean();

            if (!flag) {
                throw std::runtime_error("Invalid full chunk flag");
            }

            full = *flag;

            if (section_layout == ChunkSectionLayout::MaskedFixedBiomes && !input.read_boolean()) {
                throw std::runtime_error("Invalid ignore-old-data flag");
            }

            section_mask = read_integer(input, 65535);
        }

        if (section_mask >> section_count) {
            throw std::runtime_error("Chunk section mask exceeds dimension bounds");
        }

        if (!full) {
            if (
                !previous ||
                previous->status != WorldChunkStatus::Decoded ||
                previous->x != chunk.x ||
                previous->z != chunk.z ||
                previous->min_y != chunk.min_y ||
                previous->height != chunk.height ||
                previous->blocks.size() != block_count
            ) {
                throw std::runtime_error("Partial chunk requires a complete observed column");
            }

            inherit_sections(chunk, *previous, section_mask);
        }

        if (layout.nbt_heightmaps) {
            nbt_heightmaps(input, dimension, layout.named_nbt, !continuous, layout.spanning);
        } else if (!embedded_light) {
            packed_heightmaps(input, dimension);
        }

        if (!continuous && full && !biomes_2d) {
            const auto expected = dimension.height * 4;
            const bool fixed_biomes = section_layout == ChunkSectionLayout::MaskedFixedBiomes || section_layout == ChunkSectionLayout::Flattened3DBiomes;

            if (
                (!fixed_biomes && read_integer(input, 2048) != expected) ||
                !biome_count ||
                biome_ids.empty() ||
                biome_ids.size() != *biome_count
            ) {
                throw std::runtime_error("Chunk biome array requires matching dimension and registry data");
            }

            biomes(input, chunk.biomes, expected, !fixed_biomes, biome_ids);
        }

        const auto size = read_integer(input, maximum_world_packet_bytes);
        PacketReader sections(read_bytes(input, size));
        chunk.blocks = full ? vector<uint16_t>(block_count, 0) : previous->blocks;

        for (int32_t section = 0; section < section_count; ++section) {
            if (!(section_mask & (uint64_t{1} << section))) {
                continue;
            }

            const auto non_air = embedded_light ? 0 : read_fixed(sections, 2);

            if (non_air > 4096) {
                throw std::runtime_error("Invalid section block count");
            }

            if (layout.fluid_count && read_fixed(sections, 2) > non_air) {
                throw std::runtime_error("Invalid section fluid count");
            }

            const auto blocks = decode_palette(sections, 4096, 8, layout.packed_length, layout.maximum_state, continuous, layout.spanning, legacy_embedded_light);

            if (!embedded_light) {
                const auto counted = std::count_if(blocks.begin(), blocks.end(), [&](uint16_t state) { return !world_air(state, layout); });

                if (non_air != static_cast<uint64_t>(counted)) {
                    throw std::runtime_error("Section block count disagrees with its palette");
                }
            }

            std::copy(blocks.begin(), blocks.end(), chunk.blocks.begin() + section * 4096);

            if (continuous) {
                read_biome_palette(sections, chunk.biomes, layout, biome_count);
            } else if (embedded_light) {
                read_layer(sections, chunk.lighting.block, section);

                if (*dimension.skylight) {
                    read_layer(sections, chunk.lighting.sky, section);
                }
            }
        }

        if (full && biomes_2d) {
            chunk.column_biomes = true;
            biomes(sections, chunk.biomes, 256, false, biome_ids, legacy_embedded_light ? 1 : 4);
        }

        if (sections.has_remaining_data()) {
            throw std::runtime_error("Trailing chunk section bytes");
        }

        const auto entities = layout.block_entity_array ? read_integer(input, 1024) : 0;

        for (int32_t index = 0; index < entities; ++index) {
            if (!continuous) {
                const auto entity_payload = input.remaining();
                const auto entity = read_nbt(input, true);

                if (entity.fields.front().integer != NBT_TAG_COMPOUND) {
                    throw std::runtime_error("Invalid historical block entity root");
                }

                const auto& compound = entity.fields.front().children.back();
                const auto x = read_dimension_integer(compound, "x");
                const auto y = read_dimension_integer(compound, "y");
                const auto z = read_dimension_integer(compound, "z");
                const auto type = read_registry_name(compound, "id", entity_payload, !legacy_embedded_light);

                if (
                    x < chunk.x * 16 ||
                    x >= chunk.x * 16 + 16 ||
                    z < chunk.z * 16 ||
                    z >= chunk.z * 16 + 16 ||
                    y < dimension.min_y ||
                    y >= dimension.min_y + dimension.height
                ) {
                    throw std::runtime_error("Block entity outside chunk bounds");
                }

                const auto offset = static_cast<size_t>(y - chunk.min_y) * 256 + (z - chunk.z * 16) * 16 + (x - chunk.x * 16);
                WorldBlockEntity value;
                value.type = type;
                describe_entity(value, entity);
                chunk.block_entities.insert_or_assign(offset, std::move(value));
                continue;
            }

            const auto packed = read_fixed(input, 1);
            const auto y = signed_bits(read_fixed(input, 2), 16);

            if (y < dimension.min_y || y >= dimension.min_y + dimension.height) {
                throw std::runtime_error("Block entity outside dimension bounds");
            }

            const auto offset = static_cast<size_t>(y - chunk.min_y) * 256 + (packed & 15) * 16 + (packed >> 4);
            WorldBlockEntity value;
            value.type_id = read_integer(input, 65535);
            describe_entity(value, read_nbt(input, layout.named_nbt));
            chunk.block_entities.insert_or_assign(offset, std::move(value));
        }

        if (continuous) {
            if (layout.light_trust_edges && !input.read_boolean()) {
                throw std::runtime_error("Invalid chunk lighting trust flag");
            }

            chunk.lighting = read_lighting(input, section_count, layout);
        }

        if (chunk.block_entities.size() > 1024) {
            throw std::runtime_error("Too many block entities in the observed column");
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

std::expected<vector<WorldChunk>, string> decode_bulk_chunk_packet(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout) {
    try {
        const bool compressed_columns = layout.sections == ChunkSectionLayout::LegacyArrays17;

        if (
            (!compressed_columns && layout.sections != ChunkSectionLayout::LegacyArrays18) ||
            payload.size() > maximum_world_packet_bytes ||
            !dimension.available ||
            dimension.min_y != 0 ||
            dimension.height != 256
        ) {
            throw std::runtime_error("Unsupported or oversized bulk chunk packet");
        }

        PacketReader input(payload);
        size_t count = 0;
        span<const byte> compressed;
        bool skylight;

        if (compressed_columns) {
            count = read_fixed(input, 2);
            const auto size = read_fixed(input, 4);
            const auto flag = input.read_boolean();

            if (!flag) {
                throw std::runtime_error("Invalid compressed bulk lighting flag");
            }

            skylight = *flag;

            if (size > maximum_world_packet_bytes) {
                throw std::runtime_error("Bulk zlib payload exceeds the observation limit");
            }

            compressed = read_bytes(input, static_cast<size_t>(size));
        } else {
            const auto flag = input.read_boolean();

            if (!flag) {
                throw std::runtime_error("Invalid bulk lighting flag");
            }

            skylight = *flag;
            count = read_integer(input, maximum_bulk_chunks);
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
            const auto column = read_bytes(chunks, array_size(header, compressed_columns, skylight));
            result.push_back(array_chunk(column, header, dimension, compressed_columns, skylight, false, nullptr));
        }

        return result;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<WorldLightUpdate, string> decode_world_light_packet(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout) {
    try {
        if (
            !dimension.available ||
            !supported_dimension_bounds(dimension) ||
            layout.sections == ChunkSectionLayout::FlattenedEmbeddedLight ||
            layout.legacy_numeric_states() ||
            payload.size() > 256 * 1024
        ) {
            throw std::runtime_error("Separate lighting requires a supported masked chunk layout and dimension");
        }

        PacketReader input(payload);
        const auto x = input.read_varint();
        const auto z = input.read_varint();

        if (
            !x ||
            !z ||
            *x < -2097152 ||
            *x > 2097151 ||
            *z < -2097152 ||
            *z > 2097151 ||
            (layout.light_trust_edges && !input.read_boolean())
        ) {
            throw std::runtime_error("Invalid light packet coordinates or trust flag");
        }

        auto lighting = read_lighting(input, dimension.height / 16, layout);

        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing light packet bytes");
        }

        return WorldLightUpdate{*x, *z, std::move(lighting)};
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<void, string> validate_world_light_packet(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout) {
    const auto update = decode_world_light_packet(payload, dimension, layout);
    if (!update) {
        return std::unexpected(update.error());
    }
    return {};
}

std::expected<vector<WorldBiomeUpdate>, string> decode_world_biomes(span<const byte> payload, const WorldDimension& dimension, const ChunkPacketLayout& layout, std::optional<uint32_t> biome_count) {
    try {
        if (
            !dimension.available ||
            !supported_dimension_bounds(dimension) ||
            layout.sections != ChunkSectionLayout::Continuous ||
            (biome_count && (*biome_count == 0 || *biome_count > 65536)) ||
            payload.size() > maximum_world_packet_bytes
        ) {
            throw std::runtime_error("Invalid biome update context");
        }

        PacketReader input(payload);
        const auto count = read_integer(input, 1024);
        vector<WorldBiomeUpdate> updates;
        updates.reserve(count);

        for (int i = 0; i < count; ++i) {
            const auto z = signed_bits(read_fixed(input, 4), 32);
            const auto x = signed_bits(read_fixed(input, 4), 32);
            if (x < -2097152 || x > 2097151 || z < -2097152 || z > 2097151) {
                throw std::runtime_error("Invalid biome update coordinates");
            }

            const auto length = read_integer(input, maximum_world_packet_bytes);
            PacketReader sections(read_bytes(input, length));
            auto& update = updates.emplace_back(WorldBiomeUpdate{x, z, {}});
            update.biomes.reserve(dimension.height * 4);
            for (int section = 0; section < dimension.height / 16; ++section) {
                read_biome_palette(sections, update.biomes, layout, biome_count);
            }

            if (sections.has_remaining_data()) {
                throw std::runtime_error("Trailing biome section bytes");
            }
        }

        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing biome update bytes");
        }

        return updates;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<WorldBlockEntityUpdate, string> decode_world_block_entity(span<const byte> payload, const ChunkPacketLayout& layout) {
    try {
        PacketReader input(payload);
        WorldBlockEntityUpdate update{};
        auto& entity = update.entity;

        if (layout.sections == ChunkSectionLayout::LegacyArrays17) {
            update.x = signed_bits(read_fixed(input, 4), 32);
            update.y = signed_bits(read_fixed(input, 2), 16);
            update.z = signed_bits(read_fixed(input, 4), 32);
            entity.action = static_cast<std::uint8_t>(read_fixed(input, 1));
            const auto size = signed_bits(read_fixed(input, 2), 16);

            if (size != -1) {
                if (size <= 0) {
                    throw std::runtime_error("Invalid compressed block entity size");
                }
                const auto data = decompress_gzip_payload(read_bytes(input, size), maximum_world_packet_bytes);
                if (!data) {
                    throw std::runtime_error("Invalid compressed block entity");
                }

                PacketReader decoded(*data);
                describe_entity(entity, read_nbt(decoded, true));
                if (decoded.has_remaining_data()) {
                    throw std::runtime_error("Trailing compressed block entity data");
                }
            }
        } else {
            const auto packed = read_fixed(input, 8);
            const bool old_position = layout.sections == ChunkSectionLayout::FlattenedEmbeddedLight || layout.legacy_numeric_states();
            update.x = signed_bits(packed >> 38, 26);
            update.y = signed_bits(old_position ? packed >> 26 : packed, 12);
            update.z = signed_bits(old_position ? packed : packed >> 12, 26);
            if (layout.sections == ChunkSectionLayout::Continuous) {
                entity.type_id = read_integer(input, 65535);
            } else {
                entity.action = static_cast<std::uint8_t>(read_fixed(input, 1));
            }
            describe_entity(entity, read_nbt(input, layout.named_nbt || layout.sections != ChunkSectionLayout::Continuous));
        }

        if (input.has_remaining_data()) {
            throw std::runtime_error("Trailing block entity bytes");
        }
        return update;
    } catch (const std::runtime_error& error) {
        return std::unexpected(error.what());
    }
}

std::expected<vector<WorldBlockUpdate>, string> decode_world_block_updates(span<const byte> payload, bool section, const ChunkPacketLayout& layout) {
    try {
        PacketReader input(payload);

        if (layout.sections == ChunkSectionLayout::LegacyArrays17) {
            if (!section) {
                const auto x = signed_bits(read_fixed(input, 4), 32);
                const auto y = static_cast<int32_t>(read_fixed(input, 1));
                const auto z = signed_bits(read_fixed(input, 4), 32);
                const auto block = read_integer(input, 4095);
                const auto metadata = read_fixed(input, 1);

                if (
                    x < -33554432 ||
                    x > 33554431 ||
                    z < -33554432 ||
                    z > 33554431 ||
                    metadata > 15 ||
                    input.has_remaining_data()
                ) {
                    throw std::runtime_error("Invalid split legacy block update");
                }

                return vector<WorldBlockUpdate>{{x, y, z, static_cast<uint16_t>((block << 4) | metadata)}};
            }

            const auto x = signed_bits(read_fixed(input, 4), 32);
            const auto z = signed_bits(read_fixed(input, 4), 32);
            const auto count = read_fixed(input, 2);

            if (
                x < -2097152 ||
                x > 2097151 ||
                z < -2097152 ||
                z > 2097151 ||
                count > 32767 ||
                read_fixed(input, 4) != count * 4
            ) {
                throw std::runtime_error("Invalid legacy multi-block coordinates, count or length");
            }

            vector<WorldBlockUpdate> result;
            result.reserve(count);

            for (uint64_t index = 0; index < count; ++index) {
                const auto position = read_fixed(input, 2);
                const auto state = static_cast<uint16_t>(read_fixed(input, 2));

                result.push_back({
                    x * 16 + static_cast<int32_t>(position >> 12),
                    static_cast<int32_t>(position & 255),
                    z * 16 + static_cast<int32_t>((position >> 8) & 15),
                    state
                });
            }

            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing legacy multi-block bytes");
            }

            return result;
        }

        if (section && (layout.sections == ChunkSectionLayout::MaskedFixedBiomes || layout.numeric_dimension)) {
            const auto x = signed_bits(read_fixed(input, 4), 32);
            const auto z = signed_bits(read_fixed(input, 4), 32);

            if (
                x < -2097152 ||
                x > 2097151 ||
                z < -2097152 ||
                z > 2097151
            ) {
                throw std::runtime_error("Block update chunk coordinates exceed the supported range");
            }

            const auto count = read_integer(input, 65536);
            vector<WorldBlockUpdate> result;
            result.reserve(count);

            for (int32_t index = 0; index < count; ++index) {
                const auto horizontal = read_fixed(input, 1);
                const auto y = static_cast<int32_t>(read_fixed(input, 1));
                const auto state = static_cast<uint16_t>(read_integer(input, layout.maximum_state));

                result.push_back({x * 16 + static_cast<int32_t>(horizontal >> 4), y, z * 16 + static_cast<int32_t>(horizontal & 15), state});
            }

            if (input.has_remaining_data()) {
                throw std::runtime_error("Trailing column block update bytes");
            }

            return result;
        }

        const auto packed = read_fixed(input, 8);

        if (!section && (layout.sections == ChunkSectionLayout::FlattenedEmbeddedLight || layout.legacy_numeric_states())) {
            const auto x = signed_bits(packed >> 38, 26);
            const auto y = signed_bits(packed >> 26, 12);
            const auto z = signed_bits(packed, 26);
            const auto state = static_cast<uint16_t>(read_integer(input, layout.maximum_state));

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

        const auto count = section ? read_integer(input, 4096) : 1;
        vector<WorldBlockUpdate> result;

        for (int index = 0; index < count; ++index) {
            const auto record = section ? variable_long(input) : static_cast<uint64_t>(read_integer(input, layout.maximum_state));
            const auto state = section ? record >> 12 : record;

            if (state > layout.maximum_state || (section && (y < -127 || y > 126))) {
                throw std::runtime_error("Unsupported block state or vertical section coordinate");
            }

            result.push_back({
                section ? x * 16 + static_cast<int32_t>((record >> 8) & 15) : x,
                section ? y * 16 + static_cast<int32_t>(record & 15) : y,
                section ? z * 16 + static_cast<int32_t>((record >> 4) & 15) : z,
                static_cast<uint16_t>(state)
            });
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
