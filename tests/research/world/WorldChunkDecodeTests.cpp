// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <algorithm>
#include <iostream>
#include <limits>

namespace m1tmc::test::world_tracker {

namespace {

std::expected<std::vector<m1tmc::WorldDimension>, std::string> historical_dimensions(const vector<byte>& bytes, bool named = false) {
    const auto decoded = m1tmc::decode_world_registry_codec(bytes, named);

    if (!decoded) {
        return std::unexpected(decoded.error());
    }

    return decoded->dimensions;
}

std::expected<std::vector<m1tmc::WorldDimension>, std::string> dimensions_from_fixture(const nlohmann::json& source) {
    if (m1tmc::get_protocol_definition(source.at("protocol"))->chunks->registry_codec) {
        return historical_dimensions(payload(source, "registry"), m1tmc::get_protocol_definition(source.at("protocol"))->chunks->named_nbt);
    }

    return m1tmc::decode_world_dimensions(payload(source, "registry"));
}

}

void check_full_column_decode_validation(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");

    require(raw.size() > 65536, "Regression fixtures must include a realistic full packet beyond the generic inspector byte limit.");

    const auto dimensions = dimensions_from_fixture(source);

    require(
        dimensions &&
        dimensions->size() == 3 &&
        dimensions->front().min_y == -64 &&
        dimensions->front().height == 384 &&
        dimensions->front().transmitted,
        "Server registry NBT must determine actual vertical bounds."
    );

    const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
    const auto decoded = m1tmc::decode_chunk_packet(raw, dimensions->front(), layout);

    require(decoded.has_value(), decoded ? "" : decoded.error());
    require(
        decoded->x == -3 &&
        decoded->z == 5 &&
        decoded->blocks.size() == 24 * 4096,
        "Full columns must preserve signed coordinates and every vertical section."
    );

    if (source.contains("biomes")) {
        const auto biomes = m1tmc::decode_world_biome_count(payload(source, "biomes"));

        require(biomes && *biomes == 64, "Configuration must establish the observed biome registry size.");
        require(
            m1tmc::decode_chunk_packet(raw, dimensions->front(), layout, 64).has_value() &&
            !m1tmc::decode_chunk_packet(raw, dimensions->front(), layout, 32),
            "Direct and indirect biome IDs must obey the observed registry bound."
        );

        auto trailing = payload(source, "biomes");
        trailing.push_back(byte{0});

        require(!m1tmc::decode_world_biome_count(trailing), "Trailing biome registry bytes must invalidate its identity map.");
    }

    const auto non_air = std::count_if(decoded->blocks.begin(), decoded->blocks.end(), [&](auto state) {
        return !m1tmc::world_air(state, layout);
    });

    require(non_air == source.at("non_air").get<int>(), "Single, indirect, direct and air palettes must match the independently generated fixture.");

    for (const auto& sample : source.at("samples")) {
        const int x = sample[0];
        const int y = sample[1];
        const int z = sample[2];

        require(decoded->blocks[(y + 64) * 256 + z * 16 + x] == sample[3].get<int>(), "Block order must be Y/Z/X, including non-spanning packed-word boundaries.");
    }

    for (const auto size : {std::size_t{0}, std::size_t{7}, raw.size() / 2, raw.size() - 1}) {
        require(!m1tmc::decode_chunk_packet(std::span(raw).first(size), dimensions->front(), layout), "Truncated section, NBT and light data must be rejected atomically.");
    }

    auto extra = raw;
    extra.push_back(byte{0});

    require(!m1tmc::decode_chunk_packet(extra, dimensions->front(), layout), "Trailing packet data must never become accepted terrain.");

    m1tmc::PacketReader section_reader(raw);

    require(section_reader.read_span(8).has_value(), "Chunk coordinates must be present.");

    if (layout.nbt_heightmaps) {
        const auto heightmaps = m1tmc::decode_nbt_structure(section_reader.remaining(), {16384, 32, 4096, 2 * 1024 * 1024}, layout.named_nbt);

        require(heightmaps.status == m1tmc::StructuredDecodeStatus::Complete && section_reader.read_span(heightmaps.consumed).has_value(), "Fixture heightmap prefix must decode.");
    } else {
        const auto count = section_reader.read_varint();

        require(count.has_value(), "Typed heightmap count must decode.");

        for (int index = 0; index < *count; ++index) {
            require(section_reader.read_varint().has_value(), "Heightmap kind must decode.");

            const auto size = section_reader.read_varint();

            require(size && section_reader.read_span(static_cast<std::size_t>(*size) * 8).has_value(), "Heightmap words must decode.");
        }
    }

    require(section_reader.read_varint().has_value(), "Chunk data length must decode.");

    const auto section_offset = raw.size() - section_reader.remaining().size();
    auto bad_palette = raw;
    bad_palette[section_offset + (layout.fluid_count ? 4 : 2)] = byte{3};

    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Invalid block palette widths must fail safely.");

    bad_palette = raw;
    bad_palette[section_offset] = byte{32};

    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Impossible non-air counts must fail safely.");

    vector<byte> duplicate_registry;
    text(duplicate_registry, "minecraft:dimension_type");
    integer(duplicate_registry, 2);

    for (int index = 0; index < 2; ++index) {
        text(duplicate_registry, "minecraft:overworld");
        duplicate_registry.push_back(byte{0});
    }

    require(!m1tmc::decode_world_dimensions(duplicate_registry), "Duplicate dimension keys cannot establish registry identities.");

    auto overflow_registry = payload(source, "registry");
    const vector<byte> min_y_name{byte{3}, byte{0}, byte{5}, byte{'m'}, byte{'i'}, byte{'n'}, byte{'_'}, byte{'y'}};
    const auto min_y = std::search(overflow_registry.begin(), overflow_registry.end(), min_y_name.begin(), min_y_name.end());

    require(min_y != overflow_registry.end(), "Fixture must transmit min_y.");

    min_y[min_y_name.size()] = byte{127};
    min_y[min_y_name.size() + 1] = byte{255};
    min_y[min_y_name.size() + 2] = byte{255};
    min_y[min_y_name.size() + 3] = byte{240};
    const auto overflow_bounds = (layout.registry_codec ? historical_dimensions(overflow_registry, layout.named_nbt) : m1tmc::decode_world_dimensions(overflow_registry));

    require(overflow_bounds && !overflow_bounds->front().available, "Extreme aligned dimension bounds must not overflow into an accepted world.");

    auto excessive_height = dimensions->front();
    excessive_height.height = 528;

    require(!m1tmc::decode_chunk_packet(raw, excessive_height, layout), "Unsupported vertical allocation sizes must fail before creating block arrays.");

    auto wrong_format = layout;
    wrong_format.packed_length = !layout.packed_length;

    require(!m1tmc::decode_chunk_packet(raw, dimensions->front(), wrong_format), "Each protocol must verify its own packed-length encoding.");

    wrong_format = layout;
    wrong_format.fluid_count = !layout.fluid_count;

    require(!m1tmc::decode_chunk_packet(raw, dimensions->front(), wrong_format), "Section fluid counters cannot be borrowed across layout families.");

    if (layout.fluid_count) {
        auto bad_fluid = raw;
        bad_fluid[section_offset + 2] = byte{32};

        require(!m1tmc::decode_chunk_packet(bad_fluid, dimensions->front(), layout), "Impossible section fluid counts must be rejected.");
    }

    if (!layout.nbt_heightmaps) {
        auto bad_heightmap = raw;
        bad_heightmap[10] = byte{0};

        require(!m1tmc::decode_chunk_packet(bad_heightmap, dimensions->front(), layout), "Heightmaps must have the storage length required by dimension bounds.");
    }

    auto truncated_registry = payload(source, "registry");
    truncated_registry.pop_back();

    require(!(layout.registry_codec ? historical_dimensions(truncated_registry, layout.named_nbt) : m1tmc::decode_world_dimensions(truncated_registry)), "Malformed registry NBT must not establish dimension bounds.");
}

void check_framed_column_observations_and_lifecycle(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    const auto dimensions = dimensions_from_fixture(source);

    require(dimensions && !dimensions->empty(), "The observation fixture must establish its transmitted dimension bounds.");

    const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
    const auto decoded = m1tmc::decode_chunk_packet(raw, dimensions->front(), layout);

    require(decoded.has_value(), "The authoritative column must decode before testing asynchronous publication and lifecycle.");

    WorldTracker tracker;
    m1tmc::PlayPacketEventDispatcher dispatcher([&](const auto& observation) {
        tracker.record(observation);
    });

    if (!layout.login_registry) {
        require(dispatcher.publish(registry(protocol, payload(source, "registry"))), "Configuration evidence must queue.");
    }

    require(dispatcher.publish(event(protocol, "login", 2, payload(source, "login"))), "Play dimension identity must queue after its registry.");

    auto observed = event(protocol, "map_chunk", 3, raw);
    const auto encoded = m1tmc::encode_minecraft_packet({observed.original.identifier, raw});

    require(encoded.has_value(), "Chunk packet must retain its version-specific envelope.");

    const auto compressed = m1tmc::encode_compressed_packet(*encoded, 256);

    require(compressed.has_value(), "Full terrain fixture must compress using the existing codec.");

    const auto framed = m1tmc::encode_minecraft_frame(*compressed);

    require(framed.has_value(), "Compressed terrain packet must frame normally.");

    m1tmc::MinecraftFrameDecoder frames;

    for (std::size_t offset = 0; offset < framed->size(); offset += 71) {
        require(frames.append(std::span(*framed).subspan(offset, std::min(std::size_t{71}, framed->size() - offset))).has_value(), "Fragmented transport bytes must remain valid.");
    }

    const auto frame = frames.next_frame();

    require(frame && *frame, "A complete fragmented packet frame must be available.");

    const auto unpacked = m1tmc::decode_compressed_packet((**frame).packet_data, 256);

    require(unpacked && *unpacked == *encoded, "Forwarded compressed packet bytes must remain unchanged.");

    const auto packet = m1tmc::decode_minecraft_packet(*unpacked);

    require(
        packet &&
        packet->identifier == observed.original.identifier &&
        packet->payload == raw,
        "Packet identity and owned payload must survive normal transport decoding."
    );

    observed.original.payload = packet->payload;

    require(dispatcher.publish(observed), "Actual framed chunk observations must reach the existing dispatcher.");

    dispatcher.close();

    require(tracker.snapshot("world-connection")->pending_meshes == 1, "Mesh work must be deferred out of packet-record processing.");

    tracker.poll();
    auto snapshot = tracker.snapshot("world-connection");

    require(
        snapshot &&
        snapshot->protocol_generation == 5 &&
        snapshot->dimension.available &&
        snapshot->world_name == "minecraft:overworld",
        "Reconstruction must bind the observed connection and world."
    );
    require(
        snapshot->chunks.size() == 1 &&
        snapshot->chunks.front()->blocks == decoded->blocks &&
        !snapshot->chunks.front()->mesh->faces.empty(),
        "Published immutable chunks must contain real decoded blocks and bounded visible faces."
    );
    require(snapshot->chunks.front()->mesh->faces.size() <= 32768, "Dense terrain must respect its face budget.");

    const auto retained = snapshot;

    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "A decoded column must retain its actual load observation identity.");

    tracker.record(event(protocol, "block_change", 4, update(-44, -44, 88, 0)));

    snapshot = tracker.snapshot("world-connection");

    require(snapshot->block(-44, -44, 88) == 0 && retained->block(-44, -44, 88) != 0, "Block updates must be atomic and preserve old immutable snapshots.");
    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "Block changes must not change the chunk load identity.");
    require(snapshot->chunk(-3, 5)->mesh->sequence == 3 && snapshot->chunk(-3, 5)->sequence == 4, "Retained geometry must identify the older block observation until the queued replacement is built.");
    require(snapshot->chunk(-3, 5)->mesh == retained->chunk(-3, 5)->mesh && snapshot->pending_meshes == 1, "A block update must preserve the old immutable mesh until its replacement is ready.");

    vector<byte> section;
    fixed(section, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | (static_cast<uint64_t>(-3) & 0xfffff), 8);

    if (layout.section_trust_edges) {
        section.push_back(byte{0});
    }

    integer(section, 1);
    integer(section, (9 << 12) | (4 << 8) | (8 << 4) | 4);

    tracker.record(event(protocol, "multi_block_change", 5, section));

    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Section updates must sign-extend section Y and unpack X/Z/Y correctly.");

    tracker.record(event(protocol, "respawn", 6, respawn(source, 0, "minecraft:overworld")));

    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Same-world respawns must retain still-observed chunks.");

    vector<byte> unload;
    fixed(unload, layout.unload_z_first ? 5 : static_cast<uint64_t>(-3), 4);
    fixed(unload, layout.unload_z_first ? static_cast<uint64_t>(-3) : 5, 4);

    tracker.record(event(protocol, "unload_chunk", 7, unload));

    snapshot = tracker.snapshot("world-connection");

    require(snapshot->chunk(-3, 5)->status == WorldChunkStatus::Unloaded && !snapshot->block(-44, -44, 88), "Unloaded chunks must remain distinct from known air and unobserved chunks.");
    require(!snapshot->chunk(200, 200), "Unobserved space must have no fabricated chunk record.");

    tracker.record(event(protocol, "block_change", 8, update(-44, -44, 88, 1)));

    require(tracker.snapshot("world-connection")->ignored_updates == 1, "Updates to missing chunks must not create fictitious complete sections.");

    tracker.record(event(protocol, "map_chunk", 9, raw));

    require(tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 9, "Reloading an unloaded coordinate must create a distinct load identity even between GUI snapshots.");

    tracker.record(event(protocol, "map_chunk", 10, raw));

    require(tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 9, "A full replacement of a still-loaded chunk must retain its load identity.");

    auto broken = raw;
    broken.resize(raw.size() / 2);

    tracker.record(event(protocol, "map_chunk", 11, broken));

    snapshot = tracker.snapshot("world-connection");

    require(snapshot->chunk(-3, 5)->status == WorldChunkStatus::Unavailable && !snapshot->block(-44, -44, 88), "Malformed replacement chunks must invalidate the old evidence rather than preserve stale blocks.");

    tracker.record(event(protocol, "respawn", 12, respawn(source, 1, "minecraft:the_nether")));

    snapshot = tracker.snapshot("world-connection");

    require(
        snapshot->dimension.min_y == 0 &&
        snapshot->dimension.height == 256 &&
        snapshot->chunks.empty(),
        "Dimension transitions must discard old terrain and use the new registry bounds."
    );

    seed(tracker, source, "new-connection");

    require(tracker.snapshot("new-connection")->chunks.empty(), "A reconnect must not inherit another connection's chunks.");

    tracker.record_loss();

    require(tracker.snapshot("world-connection")->chunks.empty(), "Input loss must invalidate published evidence immediately, before queued work resumes.");

    tracker.record(event(protocol, "map_chunk", 13, raw, "new-connection"));

    require(tracker.snapshot("new-connection")->chunks.empty(), "Lost dimension observations must not be replaced with assumed defaults.");

    tracker.stop();

    require(!tracker.snapshot("world-connection"), "Stopping the owner must prevent stale snapshots from being reused.");

    std::cout << "PASS protocol " << protocol << ": full column, palette packing, framed compression, immutable updates, unloads and lifecycle\n";
}

void check_historical_registry_capture() {
    const auto source = fixture(764, "-registry");
    auto bytes = payload(source, "registry");
    const auto decoded = m1tmc::decode_world_registry_codec(bytes);

    require(
        decoded &&
        decoded->dimensions.size() == 4 &&
        decoded->biome_count == 64 &&
        decoded->dimensions[0].name == "minecraft:overworld" &&
        decoded->dimensions[0].min_y == -64 &&
        decoded->dimensions[0].height == 384 &&
        decoded->dimensions[3].name == "minecraft:the_nether" &&
        decoded->dimensions[3].height == 256,
        "The published 1.20.2 registry capture must retain numeric IDs, names and actual vertical bounds."
    );

    bytes.pop_back();

    require(!m1tmc::decode_world_registry_codec(bytes), "Truncated captured registry data must not establish a world.");

    auto reordered = payload(fixture(764), "registry");
    const vector<byte> id_tag{byte{3}, byte{0}, byte{2}, byte{'i'}, byte{'d'}};
    const auto first = std::search(reordered.begin(), reordered.end(), id_tag.begin(), id_tag.end());

    require(first != reordered.end(), "The registry fixture must expose its first numeric identity.");

    const auto second = std::search(first + id_tag.size(), reordered.end(), id_tag.begin(), id_tag.end());

    require(second != reordered.end(), "The registry fixture must expose its second numeric identity.");

    second[id_tag.size() + 3] = byte{0};

    require(!m1tmc::decode_world_registry_codec(reordered), "Duplicate numeric registry IDs must be rejected atomically.");

    first[id_tag.size() + 3] = byte{1};
    const auto sorted = m1tmc::decode_world_registry_codec(reordered);

    require(
        sorted &&
        sorted->dimensions[0].name == "minecraft:the_nether" &&
        sorted->dimensions[1].name == "minecraft:overworld",
        "Explicit registry IDs must determine identity even when NBT entries arrive in another order."
    );

    for (int protocol : {765, 767}) {
        const auto sample = fixture(protocol);
        const auto dimensions = dimensions_from_fixture(sample);

        require(
            dimensions &&
            m1tmc::decode_chunk_packet(payload(sample, "chunk"), dimensions->front(), *m1tmc::get_protocol_definition(protocol)->chunks),
            "The other releases sharing these layouts must retain their own palette bounds."
        );
    }
}
}
