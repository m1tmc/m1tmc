// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"
#include "codec/MinecraftCompression.hpp"

#include <algorithm>
#include <iostream>
#include <zlib.h>

namespace m1tmc::test::world_tracker {

namespace {

vector<byte> zlib_fixture(const vector<byte>& raw) {
    uLongf size = compressBound(raw.size());
    vector<byte> result(size);

    require(compress2(reinterpret_cast<Bytef*>(result.data()), &size, reinterpret_cast<const Bytef*>(raw.data()), raw.size(), Z_DEFAULT_COMPRESSION) == Z_OK, "Synthetic legacy chunk data must compress into a complete zlib stream.");

    result.resize(size);

    return result;
}

vector<byte> array_boundary_packet(int protocol) {
    const bool old = protocol != 47;
    vector<byte> data((old ? 4096 : 8192) * 16, byte{255});

    if (old) {
        data.insert(data.end(), 2048 * 16, byte{255});
    }

    data.insert(data.end(), 2048 * 16, byte{0x23});
    data.insert(data.end(), 2048 * 16, byte{0xef});

    if (old) {
        data.insert(data.end(), 2048 * 16, byte{255});
    }

    data.insert(data.end(), 256, byte{1});
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(-2097152), 4);
    fixed(result, 2097151, 4);
    result.push_back(byte{1});
    fixed(result, 65535, 2);

    if (old) {
        fixed(result, 65535, 2);
        const auto compressed = zlib_fixture(data);
        fixed(result, compressed.size(), 4);
        result.insert(result.end(), compressed.begin(), compressed.end());
    } else {
        integer(result, data.size());
        result.insert(result.end(), data.begin(), data.end());
    }

    return result;
}

vector<byte> array_block_update(int protocol, int state) {
    if (protocol == 47) {
        return update(-44, 90, 88, state, true);
    }

    vector<byte> result;
    fixed(result, static_cast<uint64_t>(-44), 4);
    result.push_back(byte{90});
    fixed(result, 88, 4);
    integer(result, state >> 4);
    result.push_back(static_cast<byte>(state & 15));

    return result;
}

}

void check_array_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();
    const m1tmc::WorldDimension overworld{"", 0, 256, true, true, true};
    const m1tmc::WorldDimension nether{"", 0, 256, true, true, false};

    for (int protocol : {4, 47}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const bool old = protocol == 4;
        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, overworld, layout, layout.fixed_biome_ids.size(), previous, layout.fixed_biome_ids);
        };
        const auto chunk = decode(raw);

        require(chunk.has_value(), "Array chunk must decode: " + (chunk ? std::string{} : chunk.error()));

        auto incompatible = layout;
        incompatible.sections = old ? m1tmc::ChunkSectionLayout::LegacyArrays18 : m1tmc::ChunkSectionLayout::LegacyArrays17;

        require(!m1tmc::decode_chunk_packet(raw, overworld, incompatible), "1.7 and 1.8 single-chunk layouts must not be interchangeable.");
        require(
            chunk->blocks.size() == 65536 &&
            chunk->blocks[4] == 65535 &&
            chunk->blocks[5] == 0xabc5 &&
            !mapping->find(protocol, 65535),
            "Array chunks must retain 12-bit block IDs and four-bit metadata without truncation or fabricated names."
        );

        for (const auto& row : source.at("samples")) {
            require(chunk->blocks[row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>()] == row[3].get<int>(), "Section planes, metadata nibbles and grouped lighting must preserve exact block ordering.");
        }

        const auto data_offset = source.at("offsets").at("data").get<std::size_t>();

        if (!old) {
            const vector<byte> words{
                byte{0},
                byte{0},
                byte{0x11},
                byte{0},
                byte{0x12},
                byte{0},
                byte{0x53},
                byte{3},
                byte{255},
                byte{255},
                byte{0xc5},
                byte{0xab}
            };

            require(std::equal(words.begin(), words.end(), raw.begin() + data_offset), "Independently specified 1.8 state words must encode 1:1 as 11 00, 53:3 as 53 03 and 2748:5 as c5 ab.");
        } else {
            const auto inflated = m1tmc::decompress_zlib_payload(std::span(raw).subspan(data_offset), source.at("inflated_size").get<std::size_t>(), 196864);

            require(
                inflated &&
                (*inflated)[0] == byte{0} &&
                (*inflated)[1] == byte{1} &&
                (*inflated)[4] == byte{255} &&
                (*inflated)[8192] == byte{0x10} &&
                (*inflated)[8193] == byte{0x32} &&
                (*inflated)[8194] == byte{0x5f},
                "1.7 block bytes and low-first metadata nibbles must match the specified source values."
            );
        }

        const auto maximum = decode(array_boundary_packet(protocol));

        require(
            maximum &&
            maximum->x == -2097152 &&
            maximum->z == 2097151 &&
            std::ranges::all_of(maximum->blocks, [](auto state) {
                return state == 65535;
            }),
            "Maximum section/add masks and coordinate bounds must preserve the entire unsigned state range."
        );

        const auto partial = payload(source, "partial");

        require(!decode(partial), "Partial array packets must not fabricate a baseline.");

        const auto merged = decode(partial, &*chunk);

        require(
            merged &&
            merged->blocks[16 * 256] == 17 &&
            merged->blocks[4] == 65535 &&
            chunk->blocks[16 * 256] == 0,
            "Partial section updates must retain omitted sections and immutable prior storage."
        );

        const auto low = decode(payload(source, "partial_low"), &*chunk);

        require(
            low &&
            low->blocks[4] == 16 &&
            low->blocks[5] == 16,
            "Replacing a section without add arrays must clear its previous high block bits."
        );

        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Truncated chunk headers, zlib streams and raw arrays must be rejected.");
        }

        auto malformed = raw;
        malformed.push_back(byte{0});

        require(!decode(malformed), "Single chunks must consume exactly their packet payload.");

        malformed = raw;
        malformed[old ? 13 : 11] = byte{255};

        require(!decode(malformed), "Invalid or oversized declared data lengths must not allocate unbounded buffers.");

        vector<byte> oversized_single(raw.begin(), raw.begin() + (old ? 13 : 11));

        if (old) {
            fixed(oversized_single, 2 * 1024 * 1024 + 1, 4);
        } else {
            integer(oversized_single, 2 * 1024 * 1024 + 1);
        }

        require(!decode(oversized_single), "Oversized array declarations must be rejected before reading or allocating their data.");

        if (old) {
            malformed = raw;
            malformed[12] = byte{2};

            require(!decode(malformed), "Add masks must be a subset of the primary section mask.");

            malformed = raw;
            malformed[data_offset] = byte{0};

            require(!decode(malformed), "Invalid zlib headers must not produce terrain.");

            auto short_data = zlib_fixture(vector<byte>(1, byte{0}));
            vector<byte> wrong(raw.begin(), raw.begin() + 13);
            fixed(wrong, short_data.size(), 4);
            wrong.insert(wrong.end(), short_data.begin(), short_data.end());

            require(!decode(wrong), "A complete zlib stream with the wrong inflated length must be rejected.");
        }

        const auto dark = payload(source, "chunk_nether");

        require(m1tmc::decode_chunk_packet(dark, nether, layout).has_value() && !decode(dark), "Single chunk skylight must follow the observed dimension rather than guessed payload lengths.");

        for (const auto key : {"unload", "unload_biomes"}) {
            const auto unloaded = decode(payload(source, key));

            require(
                unloaded &&
                unloaded->status == WorldChunkStatus::Unloaded &&
                unloaded->blocks.empty(),
                "Both verified empty-column unload forms must remain distinct from known air."
            );
        }

        const auto bulk_bytes = payload(source, "bulk");
        const auto bulk = m1tmc::decode_bulk_chunk_packet(bulk_bytes, overworld, layout);

        require(!m1tmc::decode_bulk_chunk_packet(bulk_bytes, overworld, incompatible), "Bulk metadata order and compression must remain format-specific.");
        require(
            bulk &&
            bulk->size() == 3 &&
            (*bulk)[0].x == -3 &&
            (*bulk)[0].z == 5 &&
            (*bulk)[1].x == 7 &&
            (*bulk)[1].z == -9 &&
            (*bulk)[2].x == -1 &&
            (*bulk)[2].z == -1 &&
            (*bulk)[0].blocks[4] == 65535 &&
            (*bulk)[1].blocks[240 * 256] == 574 &&
            (*bulk)[1].blocks[0] == 0 &&
            (*bulk)[2].status == WorldChunkStatus::Decoded &&
            std::ranges::all_of((*bulk)[2].blocks, [](auto state) {
                return state == 0;
            }),
            "Bulk metadata must retain different coordinates, section counts and boundaries; empty bulk columns are known air."
        );
        require(m1tmc::decode_bulk_chunk_packet(payload(source, "bulk_nether"), nether, layout).has_value(), "Bulk lighting flags must select the transmitted array composition.");

        auto wrong_bulk = bulk_bytes;
        const auto metadata = source.at("offsets").at("bulk_meta").get<std::size_t>();

        if (old) {
            wrong_bulk[metadata + 12 + 11] = byte{1};
        } else {
            wrong_bulk[metadata + 10 + 9] = byte{1};
        }

        require(!m1tmc::decode_bulk_chunk_packet(wrong_bulk, overworld, layout), "A malformed later entry must not shift subsequent bulk boundaries.");

        auto oversized = bulk_bytes;
        oversized[1] = byte{65};

        require(!m1tmc::decode_bulk_chunk_packet(oversized, overworld, layout), "Bulk packet counts must remain bounded.");

        auto trailing = bulk_bytes;
        trailing.push_back(byte{0});

        require(
            !m1tmc::decode_bulk_chunk_packet(trailing, overworld, layout) &&
            !m1tmc::decode_bulk_chunk_packet(vector<byte>(bulk_bytes.begin(), bulk_bytes.end() - 1), overworld, layout),
            "Bulk packets must reject trailing bytes and truncated metadata/data."
        );

        WorldTracker tracker;
        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk_bulk", 3, bulk_bytes));

        const auto original = tracker.snapshot("world-connection");

        require(
            original->retained_chunks == 3 &&
            original->release.empty() &&
            original->world_name == "Dimension 0",
            "Bulk observations must use numeric dimension ownership without guessing shared-protocol releases."
        );

        tracker.record(event(protocol, "map_chunk", 4, partial));

        require(tracker.snapshot("world-connection")->block(-48, 16, 80) == 17 && original->block(-48, 16, 80) == 0, "Partial array observations must not mutate retained snapshots.");

        tracker.record(event(protocol, "block_change", 5, array_block_update(protocol, 896)));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 896, "Historical single updates must preserve coordinates, IDs and metadata.");

        vector<byte> updates;
        fixed(updates, static_cast<uint64_t>(-3), 4);
        fixed(updates, 5, 4);

        if (old) {
            fixed(updates, 1, 2);
            fixed(updates, 4, 4);
            fixed(updates, 0x485a, 2);
            fixed(updates, 65535, 2);
        } else {
            integer(updates, 1);
            updates.push_back(byte{0x48});
            updates.push_back(byte{90});
            integer(updates, 65535);
        }

        tracker.record(event(protocol, "multi_block_change", 6, updates));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 65535, "Multi-block updates must use each release's coordinate and record encoding.");

        if (old) {
            const auto fields = m1tmc::decode_packet_structure({event(protocol, "multi_block_change", 6, updates).original.identifier, updates}, {protocol, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ServerToClient});

            require(fields.status == m1tmc::StructuredDecodeStatus::Complete, "Corrected 1.7 inspection schemas must consume the verified multi-block record: " + fields.message);
        }

        m1tmc::WorldBlockQuery query;
        query.position = {{-47, 0, 80}};
        query.name = "stone";
        query.properties["metadata"] = "1";
        const auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

        require(matches.chunks.front()->count == 1, "Array observations must support exact legacy name and metadata searches.");

        query.name.clear();
        query.properties.clear();
        query.state = 65535;
        query.position = {{-44, 0, 80}};
        const auto numeric = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

        require(numeric.chunks.front()->count == 1, "Unknown extended states must remain searchable by their full unsigned wire value.");

        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-47, 0, 80}, {-43, 0, 80}});

        require(
            region.known == 5 &&
            region.states.at(17) == 1 &&
            region.states.at(18) == 1 &&
            region.states.at(65535) == 1 &&
            region.states.at(0xabc5) == 1,
            "Region counts must preserve high block IDs and distinct metadata values."
        );

        tracker.record(event(protocol, "map_chunk", 7, raw));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full array replacements must clear omitted sections.");

        tracker.record(event(protocol, "respawn", 8, payload(source, "respawn_overworld")));

        require(tracker.snapshot("world-connection")->retained_chunks == 3, "Same-dimension respawns must preserve compatible ownership.");

        tracker.record(event(protocol, "map_chunk", 9, payload(source, "unload")));

        require(tracker.snapshot("world-connection")->server_unloads == 1 && !tracker.snapshot("world-connection")->block(-47, 0, 80), "Empty single chunks must unload the coordinate without becoming known air.");

        for (const auto key : {"respawn_nether", "respawn_end"}) {
            tracker.record(event(protocol, "respawn", 10, payload(source, key)));

            require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->dimension.skylight == false, "Historical dimension travel must invalidate old chunks and select the correct skylight environment.");

            tracker.record(event(protocol, "map_chunk_bulk", 11, payload(source, "bulk_nether")));

            require(tracker.snapshot("world-connection")->retained_chunks == 3, "Nether and End bulk terrain must decode without Overworld arrays.");
        }

        const auto before_error = tracker.snapshot("world-connection");

        tracker.record(event(protocol, "map_chunk_bulk", 12, wrong_bulk));

        require(
            tracker.snapshot("world-connection")->chunks.empty() &&
            tracker.snapshot("world-connection")->rejected == 1 &&
            before_error->retained_chunks == 3,
            "Malformed bulk data must invalidate live evidence atomically without publishing its valid prefix or mutating retained snapshots."
        );

        seed(tracker, source, "array-reconnect");

        tracker.record(event(protocol, "map_chunk", 3, raw, "array-reconnect"));
        auto generation = event(protocol, "map_chunk_bulk", 4, bulk_bytes, "array-reconnect");
        ++*generation.protocol_generation;

        tracker.record(generation);

        require(tracker.snapshot("array-reconnect")->chunks.empty(), "New protocol generations cannot inherit historical dimension ownership.");

        tracker.record_loss();

        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 3, "Observation loss must invalidate current array terrain.");

        std::cout << "PASS array family " << protocol << ": single/bulk arrays, high IDs, compression and lifecycle\n";
    }

    const auto source = fixture(5);
    WorldTracker protocol5;
    seed(protocol5, source);

    protocol5.record(event(5, "map_chunk_bulk", 3, payload(source, "bulk")));

    require(protocol5.snapshot("world-connection")->retained_chunks == 3 && mapping->states(4) == mapping->states(5), "Verified protocol 4/5 array and registry equivalence must share the implementation and mapping storage.");
    require(
        mapping->states(4)->size() == 2816 &&
        mapping->states(47)->size() == 3168 &&
        !mapping->find(4, 197 << 4) &&
        mapping->find(47, 197 << 4)->name == "minecraft:dark_oak_door",
        "1.7 and 1.8 names must retain their exact release registry bounds."
    );
    require(
        !mapping->find(4, 165 << 4) &&
        mapping->find(47, 165 << 4)->name == "minecraft:slime" &&
        !mapping->find(4, 5 << 4) &&
        !mapping->find(4, 175 << 4),
        "1.7-only mapping gaps must not acquire newer names or unverified source aliases."
    );
}

void check_pre_registry_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();

    require(mapping != nullptr, "The expanded flattened state catalog must fit its existing bounded loader.");

    for (int protocol : {107, 110, 340, 393, 477, 573}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const bool legacy = layout.sections == m1tmc::ChunkSectionLayout::LegacyEmbeddedLight;
        const bool embedded = layout.sections == m1tmc::ChunkSectionLayout::FlattenedEmbeddedLight || legacy;
        const m1tmc::WorldDimension overworld{"", 0, 256, true, true, true};
        const m1tmc::WorldDimension nether{"", 0, 256, true, true, false};
        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, overworld, layout, layout.fixed_biome_ids.size(), previous, layout.fixed_biome_ids);
        };
        const auto column = decode(raw);

        require(column.has_value(), "Flattened chunk must decode: " + (column ? std::string{} : column.error()));
        require(column->blocks.size() == 65536 && column->blocks[100 * 256] == 0, "A complete masked column must identify omitted sections as air.");

        for (const auto& row : source.at("samples")) {
            const auto offset = row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>();

            require(column->blocks[offset] == row[3].get<int>(), "Direct 13/14-bit and indirect 5/7-bit values must survive long-boundary crossings.");
        }

        const auto count = std::ranges::count_if(column->blocks, [&](auto state) {
            return !m1tmc::world_air(state, layout);
        });

        require(count == source.at("non_air").get<std::int64_t>(), "Flattened air identities and section ordering must preserve non-air totals.");

        auto wrong = layout;
        wrong.spanning = false;

        require(!m1tmc::decode_chunk_packet(raw, overworld, wrong, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids), "Spanning palettes and heightmaps must reject the later padded-long layout.");

        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Incomplete historical data must not fabricate terrain.");
        }

        auto malformed = raw;
        malformed.push_back(byte{0});

        require(!decode(malformed), "Flattened chunks must reject trailing bytes.");

        malformed = raw;
        malformed[11] = byte{127};

        require(!decode(malformed), "Primary section masks must fit the fixed vertical format.");

        malformed = raw;
        const auto biome = source.at("offsets").at("biomes").get<std::size_t>();
        malformed.at(biome + (legacy ? 0 : 3)) = byte{70};

        require(!decode(malformed), "2D and 3D biome IDs must belong to the verified historical registry.");

        const auto first = source.at("offsets").at("sections").at(0).get<std::size_t>() + (embedded ? 0 : 2);
        malformed = raw;
        malformed.at(first) = byte{0};

        require(!decode(malformed), "Flattened sections cannot use modern single-valued containers.");

        malformed = raw;
        malformed.at(first + (legacy ? 2 : 1)) |= byte{1};

        require(!decode(malformed), "Packed lengths must equal the historical spanning-long count.");

        malformed = raw;

        if (legacy) {
            malformed.at(first) = byte{14};

            require(!decode(malformed), "Legacy direct palettes must use their verified 13-bit representation.");

            malformed = raw;
            malformed.at(first + 1) = byte{1};

            require(!decode(malformed), "Legacy direct palettes must include an empty palette table.");

            wrong = layout;
            wrong.block_entity_array = !wrong.block_entity_array;

            require(!m1tmc::decode_chunk_packet(raw, overworld, wrong, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids), "Block-entity arrays must not be assumed before 1.9.3 or omitted afterward.");
            require(column->blocks[4] == 8191 && !mapping->find(protocol, 8191), "Unmapped wire values must remain exact numeric observations without fabricated named identities.");
        } else {
            malformed.at(first + 9) |= byte{63};
            malformed.at(first + 10) = byte{255};

            require(!decode(malformed), "Direct states must stay within the exact release registry.");
        }

        const auto second = source.at("offsets").at("sections").at(1).get<std::size_t>() + (embedded ? 0 : 2);
        malformed = raw;
        malformed.at(second + (legacy ? 43 : 28)) |= byte{31};

        require(!decode(malformed), "Indirect palettes must reject indices outside the transmitted palette.");

        if (!embedded) {
            malformed = raw;
            const auto height_word = source.at("offsets").at("heightmap").get<std::size_t>() + 24;
            malformed.at(height_word + 6) |= byte{1};
            malformed.at(height_word + 7) = byte{255};

            require(!decode(malformed), "Spanning heightmap values must fit the historical world height.");

            malformed = raw;
            const auto section = source.at("offsets").at("sections").at(0).get<std::size_t>();
            malformed.at(section) = byte{0};
            malformed.at(section + 1) = byte{0};

            require(!decode(malformed), "The introduced non-air counts must agree with decoded palettes.");

            const auto light = payload(source, "light");

            require(m1tmc::validate_world_light_packet(light, overworld, layout).has_value(), "1.14/1.15 lights omit the later trust flag.");
            require(!m1tmc::validate_world_light_packet(std::span(light).first(light.size() - 1), overworld, layout), "Incomplete separate light arrays must be rejected.");

            auto overlap = light;
            overlap[4] = byte{1};

            require(!m1tmc::validate_world_light_packet(overlap, overworld, layout), "Empty and populated historical light masks must not overlap.");
        } else {
            const auto dark = payload(source, "chunk_nether");

            require(m1tmc::decode_chunk_packet(dark, nether, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids).has_value(), "1.13 Nether sections contain block light and omit sky light.");
            require(!decode(dark) && !m1tmc::decode_chunk_packet(raw, nether, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids), "Embedded skylight composition must follow the observed dimension and consume exactly the section buffer.");

            auto missing = overworld;
            missing.skylight.reset();

            require(!m1tmc::decode_chunk_packet(raw, missing, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids), "An unknown lighting environment must not be guessed from packet length.");
        }

        const auto partial = payload(source, "partial");

        require(!decode(partial), "Partial flattened sections require a complete observed baseline.");

        const auto merged = decode(partial, &*column);
        const auto partial_state = legacy ? 17 : 9;

        require(
            merged &&
            merged->blocks[16 * 256] == partial_state &&
            merged->blocks[0] == column->blocks[0] &&
            merged->blocks[40 * 256] == column->blocks[40 * 256],
            "Partial chunks must merge only the included sections."
        );

        WorldTracker tracker;

        tracker.record(registry(protocol, {}));

        require(!tracker.snapshot("world-connection"), "Numeric-dimension releases must ignore fabricated Configuration registry packets.");

        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk", 3, raw));

        const auto original = tracker.snapshot("world-connection");
        const auto releases = m1tmc::get_protocol_definition(protocol)->minecraft_releases;

        require(
            original->retained_chunks == 1 &&
            original->world_name == "Dimension 0" &&
            original->dimension.name.empty() &&
            original->dimension.min_y == 0 &&
            original->dimension.height == 256 &&
            original->release == (releases.size() == 1 ? releases.front() : ""),
            "Historical Join Game must preserve numeric identity without inventing registry type keys or world names."
        );

        if (legacy) {
            auto login = payload(source, "login");
            const auto dimension_width = protocol == 107 ? 1 : 4;
            std::fill(login.begin() + 5, login.begin() + 5 + dimension_width, byte{255});
            WorldTracker initial_nether;

            initial_nether.record(event(protocol, "login", 2, login));
            initial_nether.record(event(protocol, "map_chunk", 3, payload(source, "chunk_nether")));

            const auto observed = initial_nether.snapshot("world-connection");

            require(
                observed->world_name == "Dimension -1" &&
                observed->dimension.skylight == false &&
                observed->retained_chunks == 1,
                "Initial Nether joins must decode signed byte and i32 dimensions without assuming Overworld skylight."
            );
        }

        tracker.record(event(protocol, "map_chunk", 4, partial));

        require(
            tracker.snapshot("world-connection")->block(-48, 16, 80) == partial_state &&
            original->block(-48, 16, 80) != partial_state &&
            tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 3,
            "Partial updates must preserve published snapshots and column load ownership."
        );

        const auto* states = mapping->states(protocol);
        const auto ore = std::find_if(states->begin(), states->end(), [](const auto& state) {
            return state.name == "minecraft:diamond_ore";
        });

        require(ore != states->end(), "Historical ore must have an exact release-specific state identity.");

        const auto ore_id = static_cast<int>(ore - states->begin());

        tracker.record(event(protocol, "block_change", 5, update(-44, 90, 88, ore_id, embedded)));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == ore_id, "Single-block positions must honor the 1.14 packing change.");

        m1tmc::WorldBlockQuery query;
        query.position = {{-44, 90, 88}};
        query.name = "diamond_ore";

        if (legacy) {
            query.properties["metadata"] = "0";
        }

        const auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

        require(matches.chunks.size() == 1 && matches.chunks.front()->count == 1, "Observed flattened states must be searchable by name.");

        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-44, 90, 88}, {-44, 90, 88}});

        require(region.known == 1 && region.states.at(ore_id) == 1, "Historical region statistics must preserve exact numeric state identity.");

        vector<byte> updates;
        fixed(updates, static_cast<uint64_t>(-3), 4);
        fixed(updates, 5, 4);
        integer(updates, 1);
        updates.push_back(byte{0x48});
        updates.push_back(byte{90});
        integer(updates, legacy ? 16 : 1);

        tracker.record(event(protocol, "multi_block_change", 6, updates));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == (legacy ? 16 : 1), "Historical multi-block records must use column-relative coordinates.");

        tracker.record(event(protocol, "map_chunk", 7, raw));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full chunk replacements must clear omitted sections.");

        tracker.record(event(protocol, "respawn", 8, payload(source, "respawn_overworld")));

        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Same-dimension historical respawns must retain compatible terrain.");

        for (const auto& [key, identity] : {std::pair{"respawn_nether", "Dimension -1"}, {"respawn_end", "Dimension 1"}}) {
            tracker.record(event(protocol, "respawn", 9, payload(source, key)));

            require(
                tracker.snapshot("world-connection")->chunks.empty() &&
                tracker.snapshot("world-connection")->world_name == identity &&
                tracker.snapshot("world-connection")->dimension.skylight == false,
                "Numeric dimension travel must invalidate old terrain and establish the correct lighting environment."
            );

            tracker.record(event(protocol, "map_chunk", 10, payload(source, embedded ? "chunk_nether" : "chunk")));

            require(tracker.snapshot("world-connection")->retained_chunks == 1, "Nether and End chunks must decode without Overworld lighting assumptions.");
        }

        unload(tracker, protocol, -3, 5);

        require(!tracker.snapshot("world-connection")->block(-44, 90, 88), "Historical unloads must remove block evidence.");

        auto unknown = payload(source, "respawn_overworld");
        unknown[3] = byte{2};

        tracker.record(event(protocol, "respawn", 11, unknown));

        require(!tracker.snapshot("world-connection")->dimension.available, "Unrecognized numeric dimensions must remain unavailable.");

        seed(tracker, source, "flattened-reconnect");

        require(tracker.snapshot("flattened-reconnect")->chunks.empty(), "Reconnects must not inherit previous historical columns.");

        tracker.record(event(protocol, "map_chunk", 3, raw, "flattened-reconnect"));
        auto generation = event(protocol, "map_chunk", 4, raw, "flattened-reconnect");
        ++*generation.protocol_generation;

        tracker.record(generation);

        require(tracker.snapshot("flattened-reconnect")->chunks.empty(), "Protocol generations must not inherit historical dimension ownership.");

        auto incomplete = payload(source, "login");
        incomplete.pop_back();

        tracker.record(event(protocol, "login", 5, incomplete, "flattened-reconnect"));

        require(!tracker.snapshot("flattened-reconnect")->dimension.available, "An incomplete Join Game must not install guessed dimension bounds.");

        tracker.record_loss();

        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1, "Observation loss must invalidate current data without mutating retained snapshots.");

        std::cout << "PASS pre-registry family " << protocol << ": spanning palettes, biomes, lighting, dimensions and lifecycle\n";
    }

    for (int protocol : {108, 109, 210, 315, 316, 335, 338, 401, 404, 480, 485, 490, 498, 575, 578}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

        require(tracker.snapshot("world-connection")->retained_chunks == 1 && mapping->states(protocol), "Every registered flattened release must select a verified layout and exact state table.");
    }

    require(
        mapping->states(401) == mapping->states(404) &&
        mapping->states(393) != mapping->states(401) &&
        mapping->find(393, 1126)->properties.empty() &&
        mapping->find(401, 1127)->properties.at("unstable") == "false" &&
        mapping->find(401, 8460)->name == "minecraft:dead_tube_coral" &&
        mapping->find(393, 8460)->name != "minecraft:dead_tube_coral",
        "1.13.1 must preserve the added TNT/coral states rather than borrow the incorrect upstream 1.13 alias."
    );
}

void check_masked_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();

    for (int protocol : {735, 751, 755}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const auto registry_data = m1tmc::decode_world_registry_codec(payload(source, "registry"), true, layout.fixed_dimension_height, true, layout.fixed_biome_ids);

        require(
            registry_data &&
            registry_data->dimensions.size() == 3 &&
            registry_data->biome_count == (layout.fixed_biome_ids.empty() ? 3 : 79) &&
            registry_data->biome_ids.back() == 173,
            "Historical registries must preserve sparse biome IDs and transmitted dimension identities."
        );

        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, registry_data->dimensions.front(), layout, registry_data->biome_count, previous, registry_data->biome_ids);
        };
        const auto chunk = decode(raw);

        require(chunk.has_value(), "Masked column must decode: " + (chunk ? std::string{} : chunk.error()));
        require(
            chunk->blocks.size() == 65536 &&
            chunk->min_y == 0 &&
            chunk->height == 256,
            "Historical columns must use their verified vertical format, independently of logical height."
        );

        for (const auto& row : source.at("samples")) {
            const auto offset = row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>();

            require(chunk->blocks[offset] == row[3].get<int>(), "Masked sections must preserve ascending order and padded palette values.");
        }

        const auto non_air = std::ranges::count_if(chunk->blocks, [&](auto state) {
            return !m1tmc::world_air(state, layout);
        });

        require(source.at("non_air").get<std::int64_t>() == non_air, "Masked palettes must preserve exact non-air counts and all three air identities.");

        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Truncated historical columns must be rejected.");
        }

        auto malformed = raw;
        malformed.push_back(byte{0});

        require(!decode(malformed), "Historical chunks must consume exactly their payload.");

        malformed = raw;
        const auto biome_offset = source.at("offsets").at("biomes").get<std::size_t>();
        malformed.at(biome_offset + (layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes ? 3 : 2)) = byte{70};

        require(!decode(malformed), "Unregistered sparse biome IDs must be rejected even below the maximum ID.");

        const auto first_section = source.at("offsets").at("sections").at(0).get<std::size_t>();
        malformed = raw;
        malformed.at(first_section + 2) = byte{0};

        require(!decode(malformed), "Historical sections must reject the later single-valued palette encoding.");

        malformed = raw;
        malformed.at(first_section) = byte{0};
        malformed.at(first_section + 1) = byte{0};

        require(!decode(malformed), "Non-air counts must agree with the decoded state values.");

        malformed = raw;
        malformed.at(first_section + 3) = byte{129};

        require(!decode(malformed), "Padded word counts must match the exact palette width.");

        malformed = raw;
        malformed.at(first_section + 11) |= byte{127};
        malformed.at(first_section + 12) = byte{255};

        require(!decode(malformed), "Direct palette values outside the exact release range must be rejected.");

        const auto second_section = source.at("offsets").at("sections").at(1).get<std::size_t>();
        malformed = raw;
        malformed.at(second_section + 30) |= byte{31};

        require(!decode(malformed), "Indirect palettes must reject out-of-range packed indices.");

        malformed = raw;
        const auto mask_offset = layout.sections == m1tmc::ChunkSectionLayout::MaskedBitSet ? 13 : layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes ? 12 : 11;
        malformed.at(mask_offset) = byte{127};

        require(!decode(malformed), "Primary masks must not refer to sections outside dimension bounds.");

        auto wrong = layout;
        wrong.sections = m1tmc::ChunkSectionLayout::Continuous;

        require(!m1tmc::decode_chunk_packet(raw, registry_data->dimensions.front(), wrong, registry_data->biome_count), "Masked historical chunks must reject the incompatible 1.18 layout.");

        wrong = layout;
        wrong.sections = layout.sections == m1tmc::ChunkSectionLayout::MaskedBitSet ? m1tmc::ChunkSectionLayout::Masked : m1tmc::ChunkSectionLayout::MaskedBitSet;

        require(!m1tmc::decode_chunk_packet(raw, registry_data->dimensions.front(), wrong, registry_data->biome_count, nullptr, registry_data->biome_ids), "VarInt and BitSet primary masks must not be interchangeable.");

        const auto light = payload(source, "light");

        require(m1tmc::validate_world_light_packet(light, registry_data->dimensions.front(), layout).has_value(), "Historical light masks and their separate array encodings must validate.");
        require(!m1tmc::validate_world_light_packet(std::span(light).first(light.size() - 1), registry_data->dimensions.front(), layout), "Truncated separate lighting must be rejected.");

        auto extra_light = light;
        extra_light.push_back(byte{0});

        require(!m1tmc::validate_world_light_packet(extra_light, registry_data->dimensions.front(), layout), "Lighting must reject trailing bytes.");

        WorldTracker tracker;
        seed(tracker, source);

        WorldTracker lighting;
        seed(lighting, source);
        auto before_column = light;
        before_column.erase(before_column.begin());
        vector<byte> coordinate;
        integer(coordinate, -3);
        before_column.insert(before_column.begin(), coordinate.begin(), coordinate.end());

        lighting.record(event(protocol, "update_light", 3, before_column));
        require(lighting.snapshot("world-connection")->chunks.empty(), "Light arriving first must not invent a column.");
        lighting.record(event(protocol, "map_chunk", 4, raw));
        const auto lit = lighting.snapshot("world-connection");
        const auto minimum = lit->dimension.min_y;

        require(
            lit->environment(-48, minimum, 80).sky_light == 15 &&
            lit->environment(-48, minimum + 16, 80).block_light == 0 &&
            !lit->environment(-48, minimum + 32, 80).block_light,
            "An earlier separate light packet must distinguish received values, explicit zero and omitted sections."
        );

        unload(lighting, protocol, -3, 5, 5);
        lighting.record(event(protocol, "update_light", 3, before_column));
        lighting.record(event(protocol, "map_chunk", 6, raw));
        require(!lighting.snapshot("world-connection")->environment(-48, minimum, 80).sky_light, "A new column must not inherit light from before the unload.");

        tracker.record(event(protocol, "map_chunk", 3, raw));

        const auto original = tracker.snapshot("world-connection");

        require(
            original->retained_chunks == 1 &&
            original->dimension.available &&
            original->world_name == "minecraft:overworld",
            "Join Game must establish terrain ownership without Configuration packets."
        );

        tracker.record(event(protocol, "update_light", 4, light));

        require(tracker.snapshot("world-connection")->rejected == 0, "Valid separate lighting must not reject or replace terrain.");

        tracker.record(event(protocol, "update_light", 5, extra_light));

        require(tracker.snapshot("world-connection")->rejected == 1 && tracker.snapshot("world-connection")->retained_chunks == 1, "Malformed light data must be reported without fabricating terrain or altering decoded blocks.");

        if (source.contains("partial")) {
            const auto partial = payload(source, "partial");

            require(!decode(partial), "A partial update cannot fabricate the missing baseline column.");

            const auto merged = decode(partial, &*chunk);

            require(
                merged &&
                merged->blocks[16 * 256] == 9 &&
                merged->blocks[0] == chunk->blocks[0] &&
                merged->blocks[40 * 256] == chunk->blocks[40 * 256],
                "Partial packets must replace only the masked sections."
            );

            tracker.record(event(protocol, "map_chunk", 6, partial));

            require(
                tracker.snapshot("world-connection")->block(-48, 16, 80) == 9 &&
                original->block(-48, 16, 80) != 9 &&
                tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 3,
                "Partial merges must preserve immutable snapshots and column load identity."
            );
        }

        const auto* states = mapping->states(protocol);
        const auto ore = std::find_if(states->begin(), states->end(), [](const auto& state) {
            return state.name == "minecraft:diamond_ore";
        });

        require(ore != states->end(), "Historical state tables must identify diamond ore exactly.");

        const auto ore_id = static_cast<int>(ore - states->begin());

        tracker.record(event(protocol, "block_change", 7, update(-44, 90, 88, ore_id)));
        m1tmc::WorldBlockQuery query;
        query.name = "diamond_ore";
        auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

        require(matches.chunks.size() == 1 && matches.chunks[0]->count >= 1, "Historical block changes must be searchable by their release-specific name.");

        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-44, 90, 88}, {-44, 90, 88}});

        require(region.known == 1 && region.states.at(ore_id) == 1, "Region inspection must preserve exact observed historical IDs.");

        vector<byte> multiple;

        if (layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes) {
            fixed(multiple, static_cast<uint64_t>(-3), 4);
            fixed(multiple, 5, 4);
            integer(multiple, 1);
            multiple.push_back(byte{0x48});
            multiple.push_back(byte{90});
            integer(multiple, 1);
        } else {
            fixed(multiple, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | 5, 8);
            multiple.push_back(byte{1});
            integer(multiple, 1);
            integer(multiple, (1 << 12) | (4 << 8) | (8 << 4) | 10);
        }

        tracker.record(event(protocol, "multi_block_change", 8, multiple));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 1, "Column and section update formats must target the correct block.");

        tracker.record(event(protocol, "map_chunk", 9, raw));

        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full replacements must clear omitted air sections rather than retain old blocks.");

        tracker.record(event(protocol, "respawn", 10, payload(source, "respawn_overworld")));

        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Same-dimension respawns must retain compatible observations.");

        tracker.record(event(protocol, "respawn", 11, payload(source, "respawn_nether")));

        require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->dimension.height == 256, "Dimension travel must invalidate chunks and preserve physical height even with a 128-block logical height.");

        tracker.record(event(protocol, "respawn", 12, payload(source, "respawn_overworld")));
        tracker.record(event(protocol, "map_chunk", 13, raw));
        unload(tracker, protocol, -3, 5);

        require(!tracker.snapshot("world-connection")->block(-44, 90, 88), "Historical unloads must remove search and region evidence.");

        seed(tracker, source, "historical-reconnect");

        require(tracker.snapshot("historical-reconnect")->chunks.empty(), "Reconnects must not inherit prior columns.");

        tracker.record(event(protocol, "map_chunk", 3, raw, "historical-reconnect"));
        auto generation = event(protocol, "map_chunk", 4, raw, "historical-reconnect");
        ++*generation.protocol_generation;

        tracker.record(generation);

        require(tracker.snapshot("historical-reconnect")->chunks.empty(), "Protocol generations must not reuse historical registry ownership.");

        tracker.record_loss();

        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1, "Loss must invalidate current terrain while retained immutable snapshots remain unchanged.");

        const auto published = fixture(protocol, "-join");
        WorldTracker reference;

        reference.record(event(protocol, "login", 2, payload(published, "login")));

        const auto observed = reference.snapshot("world-connection");

        require(
            observed->dimension.available &&
            observed->dimension.min_y == 0 &&
            observed->dimension.height == 256 &&
            observed->world_name == "minecraft:overworld",
            "Re-encoded published Join Game data must establish actual historical dimensions."
        );

        reference.record(event(protocol, "map_chunk", 3, raw));

        require(reference.snapshot("world-connection")->retained_chunks == 1, "Published sparse registries must accept compatible historical chunk fixtures.");

        auto truncated_login = payload(published, "login");
        truncated_login.pop_back();

        reference.record(event(protocol, "login", 4, truncated_login));

        require(!reference.snapshot("world-connection")->dimension.available && reference.snapshot("world-connection")->chunks.empty(), "Malformed Join Game must not install partial registry state or preserve stale terrain.");

        std::cout << "PASS historical masked family " << protocol << ": registries, palettes, partial updates, lights and lifecycle\n";
    }

    for (int protocol : {736, 753, 754, 756}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Every registered historical release must select its verified layout and mapping.");
    }

    require(
        mapping->states(735)->size() == 17104 &&
        mapping->states(736) == mapping->states(735) &&
        mapping->states(751)->size() == 17112 &&
        mapping->states(753) == mapping->states(751) &&
        mapping->states(754) == mapping->states(751) &&
        mapping->states(755) == mapping->states(756) &&
        mapping->states(755) == mapping->states(757),
        "Only byte-equivalent historical state identities may share immutable tables."
    );
}

void check_preconfiguration_world_family() {
    for (int protocol : {757, 759, 763}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        WorldTracker tracker;

        tracker.record(registry(protocol, payload(source, "registry")));

        require(!tracker.snapshot("world-connection"), "Pre-Configuration protocols must ignore fabricated Configuration registry events.");

        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

        const auto original = tracker.snapshot("world-connection");

        require(
            original->retained_chunks == 1 &&
            original->dimension.min_y == -64 &&
            original->dimension.height == 384,
            "Join Game must establish the dimension and negative-Y terrain without a Configuration phase."
        );
        require(!layout.inline_dimension || original->dimension.name.empty(), "Inline dimension NBT must not invent a registry type name.");

        const auto& variable = source.at("variable_world");

        tracker.record(event(protocol, "login", 10, payload(variable, "login")));

        const auto changed = tracker.snapshot("world-connection");
        const int minimum = variable.at("minimum_y");
        const int height = variable.at("height");

        require(
            changed->chunks.empty() &&
            changed->world > original->world &&
            original->retained_chunks == 1 &&
            changed->dimension.min_y == minimum &&
            changed->dimension.height == height,
            "A new Join Game registry must replace old bounds atomically and preserve immutable retained snapshots."
        );

        tracker.record(event(protocol, "map_chunk", 11, payload(variable, "chunk")));

        const auto terrain = tracker.snapshot("world-connection");

        require(
            terrain->retained_chunks == 1 &&
            terrain->block(-48, minimum, 80).has_value() &&
            !terrain->block(-48, minimum - 1, 80) &&
            !terrain->block(-48, minimum + height, 80),
            "Section counts and vertical indexing must follow observed variable-height bounds."
        );

        if (layout.inline_dimension) {
            seed(tracker, source);

            tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
            auto dimension = respawn(source, 0, "minecraft:overworld");
            const vector<byte> key{
                byte{1},
                byte{0},
                byte{12},
                byte{'h'},
                byte{'a'},
                byte{'s'},
                byte{'_'},
                byte{'s'},
                byte{'k'},
                byte{'y'},
                byte{'l'},
                byte{'i'},
                byte{'g'},
                byte{'h'},
                byte{'t'}
            };
            const auto flag = std::search(dimension.begin(), dimension.end(), key.begin(), key.end());

            require(flag != dimension.end(), "Inline dimension fixture must transmit its skylight identity.");

            flag[key.size()] = byte{0};

            tracker.record(event(protocol, "respawn", 12, dimension));

            require(tracker.snapshot("world-connection")->chunks.empty(), "Changed inline dimension definitions must invalidate terrain even when names and bounds do not change.");
        }

        tracker.record_loss();

        tracker.record(event(protocol, "respawn", 13, respawn(source, 0, "minecraft:overworld")));

        require(!tracker.snapshot("world-connection")->dimension.available, "Respawn alone must not restore registry ownership after observation loss.");

        seed(tracker, source, "reconnected-world");

        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk"), "reconnected-world"));

        require(tracker.snapshot("reconnected-world")->retained_chunks == 1, "A reconnect must establish fresh registry and terrain ownership.");

        auto malformed = payload(source, "login");
        malformed.pop_back();

        tracker.record(event(protocol, "login", 20, malformed, "reconnected-world"));

        require(!tracker.snapshot("reconnected-world")->dimension.available && tracker.snapshot("reconnected-world")->chunks.empty(), "An incomplete Join Game must invalidate the old world without installing partial registry data.");

        auto wrong = layout;
        wrong.named_nbt = false;

        require(!m1tmc::decode_chunk_packet(payload(source, "chunk"), original->dimension, wrong), "Named NBT chunk data must reject an incompatible anonymous-root layout.");

        wrong = layout;
        wrong.light_trust_edges = !wrong.light_trust_edges;

        require(!m1tmc::decode_chunk_packet(payload(source, "chunk"), original->dimension, wrong), "Chunk lighting flags cannot be borrowed across historical layout families.");

        const auto capture = fixture(protocol, "-join");
        WorldTracker captured;

        captured.record(event(protocol, "login", 2, payload(capture, "login")));

        const auto observed = captured.snapshot("world-connection");

        require(
            observed &&
            observed->dimension.available &&
            observed->dimension.min_y == -64 &&
            observed->dimension.height == 384 &&
            observed->world_name == "minecraft:overworld",
            "Re-encoded published Join Game data must establish its actual observed world bounds."
        );

        captured.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

        require(captured.snapshot("world-connection")->retained_chunks == 1, "Published registries must accept valid compatible chunk palettes.");
    }

    for (int protocol : {758, 760, 761, 762}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);

        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));

        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Other verified releases must retain their exact registry and palette ranges.");
    }
}

}
