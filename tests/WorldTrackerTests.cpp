#include "WorldFixtureSupport.hpp"
#include "research/WorldTracker.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/PacketReader.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <chrono>
#include <iostream>

namespace {

using m1tmc::test::require;
using m1tmc::test::world::event;
using m1tmc::test::world::fixture;
using m1tmc::test::world::payload;
using m1tmc::test::world::registry;
using m1tmc::test::world::fixed;
using m1tmc::test::world::integer;
using m1tmc::test::world::text;
using m1tmc::WorldChunkStatus;
using m1tmc::WorldTracker;
using std::byte;
using std::int32_t;
using std::uint64_t;
using std::vector;

void seed(WorldTracker& tracker, const nlohmann::json& source, const std::string& session = "world-connection") {
    const int protocol = source.at("protocol");
    tracker.record(registry(protocol, payload(source, "registry"), session));
    tracker.record(event(protocol, "login", 2, payload(source, "login"), session));
}

vector<byte> update(int x, int y, int z, int state) {
    vector<byte> result;
    fixed(result, (static_cast<uint64_t>(x) & 0x3ffffff) << 38 | (static_cast<uint64_t>(z) & 0x3ffffff) << 12 | (static_cast<uint64_t>(y) & 4095), 8);
    integer(result, state);
    return result;
}

vector<byte> column(const vector<byte>& original, int x, int z) {
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(x), 4);
    fixed(result, static_cast<uint64_t>(z), 4);
    result.insert(result.end(), original.begin() + 8, original.end());
    return result;
}

void center(WorldTracker& tracker, int protocol, int x, int z) {
    vector<byte> result;
    integer(result, x);
    integer(result, z);
    tracker.record(event(protocol, "update_view_position", 2, result));
}

void unload(WorldTracker& tracker, int protocol, int x, int z) {
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(z), 4);
    fixed(result, static_cast<uint64_t>(x), 4);
    tracker.record(event(protocol, "unload_chunk", 10000, result));
}

void finish_meshes(WorldTracker& tracker) {
    for (int attempt = 0; attempt < 64 && tracker.snapshot("world-connection")->pending_meshes; ++attempt) {
        tracker.poll();
    }
    require(tracker.snapshot("world-connection")->pending_meshes == 0, "The bounded mesh work must finish.");
}

vector<byte> respawn(const nlohmann::json& source, int dimension, const std::string& name) {
    const auto login = payload(source, "login");
    const int protocol = source.at("protocol");
    const auto login_event = event(protocol, "login", 1, login);
    const auto fields = m1tmc::decode_packet_structure({login_event.original.identifier, login}, login_event.original.context);
    const auto field = std::find_if(fields.fields.begin(), fields.fields.end(), [](const auto& value) { return value.name == "worldState"; });
    require(field != fields.fields.end(), "Registered spawn layout must expose worldState.");
    m1tmc::PacketReader reader{std::span(login).subspan(field->offset, field->length)};
    require(reader.read_varint().has_value() && reader.read_string(256).has_value(), "Spawn type and world name must decode.");
    vector<byte> result;
    integer(result, dimension);
    text(result, name);
    result.insert(result.end(), reader.remaining().begin(), reader.remaining().end());
    result.push_back(byte{0});
    return result;
}

void check_full_column(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    require(raw.size() > 65536, "Regression fixtures must include a realistic full packet beyond the generic inspector byte limit.");
    const auto dimensions = m1tmc::decode_world_dimensions(payload(source, "registry"));
    require(dimensions && dimensions->size() == 3 && dimensions->front().min_y == -64 && dimensions->front().height == 384 && dimensions->front().transmitted,
        "Server registry NBT must determine actual vertical bounds.");
    const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
    const auto decoded = m1tmc::decode_chunk_packet(raw, dimensions->front(), layout);
    require(decoded.has_value(), decoded ? "" : decoded.error());
    require(decoded->x == -3 && decoded->z == 5 && decoded->blocks.size() == 24 * 4096, "Full columns must preserve signed coordinates and every vertical section.");
    const auto non_air = std::count_if(decoded->blocks.begin(), decoded->blocks.end(), [&](auto state) { return !m1tmc::world_air(state, layout); });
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
        const auto heightmaps = m1tmc::decode_nbt_structure(section_reader.remaining(), {16384, 32, 4096, 2 * 1024 * 1024});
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
    bad_palette[section_offset + 2] = byte{3};
    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Invalid block palette widths must fail safely.");
    bad_palette = raw;
    bad_palette[section_offset] = byte{32};
    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Impossible non-air counts must fail safely.");
    auto overflow_registry = payload(source, "registry");
    const vector<byte> min_y_name{byte{3}, byte{0}, byte{5}, byte{'m'}, byte{'i'}, byte{'n'}, byte{'_'}, byte{'y'}};
    const auto min_y = std::search(overflow_registry.begin(), overflow_registry.end(), min_y_name.begin(), min_y_name.end());
    require(min_y != overflow_registry.end(), "Fixture must transmit min_y.");
    min_y[min_y_name.size()] = byte{127};
    min_y[min_y_name.size() + 1] = byte{255};
    min_y[min_y_name.size() + 2] = byte{255};
    min_y[min_y_name.size() + 3] = byte{240};
    const auto overflow_bounds = m1tmc::decode_world_dimensions(overflow_registry);
    require(overflow_bounds && !overflow_bounds->front().available, "Extreme aligned dimension bounds must not overflow into an accepted world.");
    auto excessive_height = dimensions->front();
    excessive_height.height = 528;
    require(!m1tmc::decode_chunk_packet(raw, excessive_height, layout), "Unsupported vertical allocation sizes must fail before creating block arrays.");
    auto wrong_format = layout;
    wrong_format.packed_length = !layout.packed_length;
    require(!m1tmc::decode_chunk_packet(raw, dimensions->front(), wrong_format), "Each protocol must verify its own packed-length encoding.");
    auto truncated_registry = payload(source, "registry");
    truncated_registry.pop_back();
    require(!m1tmc::decode_world_dimensions(truncated_registry), "Malformed registry NBT must not establish dimension bounds.");
    WorldTracker tracker;
    m1tmc::PlayPacketEventDispatcher dispatcher([&](const auto& observation) { tracker.record(observation); });
    require(dispatcher.publish(registry(protocol, payload(source, "registry"))), "Configuration evidence must queue.");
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
    require(packet && packet->identifier == observed.original.identifier && packet->payload == raw, "Packet identity and owned payload must survive normal transport decoding.");
    observed.original.payload = packet->payload;
    require(dispatcher.publish(observed), "Actual framed chunk observations must reach the existing dispatcher.");
    dispatcher.close();
    require(tracker.snapshot("world-connection")->pending_meshes == 1, "Mesh work must be deferred out of packet-record processing.");
    tracker.poll();
    auto snapshot = tracker.snapshot("world-connection");
    require(snapshot && snapshot->protocol_generation == 5 && snapshot->dimension.available && snapshot->world_name == "minecraft:overworld", "Reconstruction must bind the observed connection and world.");
    require(snapshot->chunks.size() == 1 && snapshot->chunks.front()->blocks == decoded->blocks && !snapshot->chunks.front()->mesh->faces.empty(), "Published immutable chunks must contain real decoded blocks and bounded visible faces.");
    require(snapshot->chunks.front()->mesh->faces.size() <= 32768, "Dense terrain must respect its face budget.");
    const auto retained = snapshot;
    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "A decoded column must retain its actual load observation identity.");
    tracker.record(event(protocol, "block_change", 4, update(-44, -44, 88, 0)));
    snapshot = tracker.snapshot("world-connection");
    require(snapshot->block(-44, -44, 88) == 0 && retained->block(-44, -44, 88) != 0, "Block updates must be atomic and preserve old immutable snapshots.");
    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "Block changes must not change the chunk load identity.");
    require(snapshot->chunk(-3, 5)->mesh == retained->chunk(-3, 5)->mesh && snapshot->pending_meshes == 1,
        "A block update must preserve the old immutable mesh until its replacement is ready.");
    vector<byte> section;
    fixed(section, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | (static_cast<uint64_t>(-3) & 0xfffff), 8);
    integer(section, 1);
    integer(section, (9 << 12) | (4 << 8) | (8 << 4) | 4);
    tracker.record(event(protocol, "multi_block_change", 5, section));
    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Section updates must sign-extend section Y and unpack X/Z/Y correctly.");
    tracker.record(event(protocol, "respawn", 6, respawn(source, 0, "minecraft:overworld")));
    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Same-world respawns must retain still-observed chunks.");
    vector<byte> unload;
    fixed(unload, 5, 4);
    fixed(unload, static_cast<uint64_t>(-3), 4);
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
    require(snapshot->dimension.min_y == 0 && snapshot->dimension.height == 256 && snapshot->chunks.empty(), "Dimension transitions must discard old terrain and use the new registry bounds.");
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

void check_chunk_boundaries() {
    for (const int protocol : {769, 772}) {
        const auto source = fixture(protocol);
        const auto original = payload(source, "chunk");
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        m1tmc::PacketReader reader(original);
        require(reader.read_span(8).has_value(), "Fixture must contain chunk coordinates.");
        if (layout.nbt_heightmaps) {
            const auto heightmap = m1tmc::decode_nbt_structure(reader.remaining(), {16384, 32, 4096, 2 * 1024 * 1024});
            require(reader.read_span(heightmap.consumed).has_value(), "Fixture heightmap must fit.");
        } else {
            const auto count = reader.read_varint();
            require(count.has_value(), "Fixture heightmap count must decode.");
            for (int index = 0; index < *count; ++index) {
                require(reader.read_varint().has_value(), "Heightmap kind must decode.");
                const auto words = reader.read_varint();
                require(words && reader.read_span(static_cast<std::size_t>(*words) * 8).has_value(), "Heightmap words must fit.");
            }
        }
        const auto length_offset = original.size() - reader.remaining().size();
        const auto length = reader.read_varint();
        require(length && reader.read_span(*length).has_value(), "Fixture section body must fit.");
        vector<byte> sections;
        for (int section = 0; section < 24; ++section) {
            fixed(sections, 4096, 2);
            sections.insert(sections.end(), {byte{0}, byte{1}});
            if (layout.packed_length) {
                sections.push_back(byte{0});
            }
            sections.insert(sections.end(), {byte{0}, byte{1}});
            if (layout.packed_length) {
                sections.push_back(byte{0});
            }
        }
        vector<byte> solid(original.begin(), original.begin() + length_offset);
        integer(solid, static_cast<int32_t>(sections.size()));
        solid.insert(solid.end(), sections.begin(), sections.end());
        solid.insert(solid.end(), reader.remaining().begin(), reader.remaining().end());
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, solid));
        finish_meshes(tracker);
        const auto isolated = tracker.snapshot("world-connection")->chunk(-3, 5)->mesh->faces.size();
        require(isolated == 4 * 16 * 384 + 2 * 256, "Interior block faces must be culled across vertical sections.");
        solid[3] = byte{254};
        tracker.record(event(protocol, "map_chunk", 4, solid));
        finish_meshes(tracker);
        const auto joined = tracker.snapshot("world-connection");
        require(joined->chunk(-3, 5)->mesh->faces.size() == isolated - 16 * 384 && joined->chunk(-2, 5)->mesh->faces.size() == isolated - 16 * 384,
            "Adjacent decoded chunks must remove shared faces without rebuilding unrelated chunks.");
        const auto left_mesh = joined->chunk(-3, 5)->mesh;
        const auto right_mesh = joined->chunk(-2, 5)->mesh;
        tracker.record(event(protocol, "block_change", 5, update(-33, 0, 88, 0)));
        const auto pending = tracker.snapshot("world-connection");
        require(pending->pending_meshes == 2 && pending->chunk(-3, 5)->mesh == left_mesh && pending->chunk(-2, 5)->mesh == right_mesh,
            "A shared-edge edit must preserve both old meshes until their replacements are ready.");
        finish_meshes(tracker);
        const auto opened = tracker.snapshot("world-connection");
        require(opened->chunk(-3, 5)->mesh->faces.size() == left_mesh->faces.size() + 5
            && opened->chunk(-2, 5)->mesh->faces.size() == right_mesh->faces.size() + 1,
            "Removing a boundary block must expose the exact faces on both sides of the chunk edge.");
        tracker.record(event(protocol, "block_change", 6, update(-33, 0, 88, 1)));
        finish_meshes(tracker);
        vector<byte> unload;
        fixed(unload, 5, 4);
        fixed(unload, static_cast<uint64_t>(-2), 4);
        tracker.record(event(protocol, "unload_chunk", 5, unload));
        finish_meshes(tracker);
        require(tracker.snapshot("world-connection")->chunk(-3, 5)->mesh->faces.size() == isolated,
            "Unloading a neighbor must expose the retained chunk boundary again.");
    }
}

void check_movement_retention(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    std::set<std::pair<int, int>> loaded;
    uint64_t sequence = 3;
    const auto started = std::chrono::steady_clock::now();
    const auto visit = [&](int player_x) {
        center(tracker, protocol, player_x, 0);
        std::set<std::pair<int, int>> next;
        for (int x = player_x - 8; x <= player_x + 8; ++x) {
            for (int z = -8; z <= 8; ++z) {
                next.emplace(x, z);
                if (!loaded.contains({x, z})) {
                    tracker.record(event(protocol, "map_chunk", sequence++, column(raw, x, z)));
                }
            }
        }
        for (const auto& coordinate : loaded) {
            if (!next.contains(coordinate)) {
                unload(tracker, protocol, coordinate.first, coordinate.second);
            }
        }
        loaded = std::move(next);
        tracker.poll();
        const auto snapshot = tracker.snapshot("world-connection");
        for (const auto& coordinate : loaded) {
            const auto chunk = snapshot->chunk(coordinate.first, coordinate.second);
            require(chunk && chunk->status == WorldChunkStatus::Decoded, "Every column in the observed 17 by 17 view must remain retained during movement and return visits.");
        }
        require(snapshot->evicted == 0 && snapshot->not_retained == 0, "A normal 289-column server view must not thrash when block or mesh data grows.");
        require(snapshot->bytes <= 128 * 1024 * 1024 && snapshot->mesh_bytes <= 64 * 1024 * 1024 && snapshot->chunks.size() <= 289 + 128,
            "Raw blocks, meshes and unload records must obey independent bounds.");
    };
    for (int x = 0; x <= 12; ++x) {
        visit(x);
    }
    for (int x = 11; x >= 0; --x) {
        visit(x);
    }
    const auto snapshot = tracker.snapshot("world-connection");
    require(snapshot->decoded_chunks == 289 + 24 * 17 && snapshot->server_unloads == 24 * 17,
        "Decoded chunk packets, server unloads and actual local evictions must be separate counters.");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    std::cout << "Protocol " << protocol << ": 697 full-column fixtures, 24 chunk-boundary crossings, zero local evictions in " << elapsed << " ms (CPU only)\n";
}

void check_mesh_updates_and_pressure() {
    for (const int protocol : {769, 772}) {
        const auto source = fixture(protocol);
        const auto raw = payload(source, "chunk");
        WorldTracker tracker;
        seed(tracker, source);
        center(tracker, protocol, -3, 5);
        tracker.record(event(protocol, "map_chunk", 3, raw));
        tracker.record(event(protocol, "map_chunk", 4, column(raw, -2, 5)));
        finish_meshes(tracker);
        auto before = tracker.snapshot("world-connection");
        const auto neighbor = before->chunk(-2, 5)->mesh;
        for (int frame = 0; frame < 12; ++frame) {
            const auto old_mesh = before->chunk(-3, 5)->mesh;
            for (int change = 0; change < 8; ++change) {
                tracker.record(event(protocol, "block_change", 5 + frame * 8 + change, update(-44, -44, 88, change % 2 ? 0 : 9)));
                const auto changed = tracker.snapshot("world-connection");
                require(changed->chunk(-3, 5)->mesh == old_mesh && changed->chunk(-2, 5)->mesh == neighbor,
                    "Door-like repeated state changes, placement and breaking must keep both existing meshes visible while queued.");
                require(changed->pending_meshes == 1, "Interior block changes must coalesce into one rebuild without dirtying neighbors.");
            }
            const auto builds = before->mesh_rebuilds;
            tracker.poll();
            before = tracker.snapshot("world-connection");
            require(before->chunk(-3, 5)->mesh != old_mesh && before->chunk(-2, 5)->mesh == neighbor && before->mesh_rebuilds == builds + 1,
                "Publishing a finished update must atomically replace only the affected mesh.");
        }
        tracker.record(event(protocol, "block_change", 200, update(-44, -44, 88, 0)));
        require(tracker.snapshot("world-connection")->pending_meshes == 0, "Identical block states must not schedule redundant mesh or GPU updates.");
        tracker.record(event(protocol, "block_change", 201, update(-33, -44, 88, 9)));
        require(tracker.snapshot("world-connection")->pending_meshes == 2, "Chunk-edge edits must invalidate both sides of a shared boundary.");
        const auto immutable = before->chunk(-3, 5)->mesh;
        tracker.poll();
        require(before->chunk(-3, 5)->mesh == immutable, "Previously published mesh evidence must remain immutable.");

        m1tmc::WorldTrackerLimits limits{1, 9, 3 * 1024 * 1024, 128};
        limits.mesh_bytes = 2 * (sizeof(m1tmc::WorldMesh) + 128 * sizeof(m1tmc::WorldFace));
        WorldTracker bounded(limits);
        seed(bounded, source);
        center(bounded, protocol, 0, 0);
        for (int x = -8; x <= 8; ++x) {
            bounded.record(event(protocol, "map_chunk", 10 + x, column(raw, x, 0)));
        }
        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }
        auto snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunks.size() == 9 && snapshot->chunk(-4, 0) && snapshot->chunk(4, 0), "Local pressure must retain the nearest columns rather than arrival order.");
        require(snapshot->mesh_bytes <= limits.mesh_bytes && snapshot->mesh_rebuilds == 2 && snapshot->deferred_meshes == 7 && snapshot->pending_meshes == 0,
            "Mesh pressure must defer distant geometry without repeated reconstruction or block eviction.");
        const auto visible_mesh = snapshot->chunk(0, 0)->mesh;
        bounded.record(event(protocol, "block_change", 90, update(4, -44, 8, 9)));
        require(bounded.snapshot("world-connection")->chunk(0, 0)->mesh == visible_mesh,
            "Even at the geometry limit a pending block edit must keep its old mesh.");
        bounded.poll();
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunk(0, 0)->mesh && snapshot->chunk(0, 0)->mesh != visible_mesh && snapshot->mesh_evictions == 0,
            "Rebuilding an admitted mesh must not evict other geometry merely to reserve temporary work.");
        const auto evictions = snapshot->evicted;
        for (int repeat = 0; repeat < 32; ++repeat) {
            bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 100, 100)));
        }
        for (int x = 100; x < 400; ++x) {
            unload(bounded, protocol, x, 100);
        }
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->evicted == evictions && snapshot->not_retained >= 32 && snapshot->server_unloads == 300 && snapshot->chunks.size() <= 9 + 128,
            "Rejected distant arrivals and pruned unload records must not evict nearby blocks or inflate local eviction counts.");
        center(bounded, protocol, 4, 0);
        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunk(4, 0)->mesh && snapshot->chunk(3, 0)->mesh && snapshot->evicted == evictions,
            "Changing the observed player center must move the geometry budget without discarding retained blocks.");
        require(snapshot->mesh_rebuilds == 5 && snapshot->mesh_evictions == 2 && snapshot->mesh_bytes <= limits.mesh_bytes,
            "A stable center must not repeatedly evict and rebuild the same geometry.");

        WorldTracker byte_bounded({1, 64, 768 * 1024, 128});
        seed(byte_bounded, source);
        center(byte_bounded, protocol, 0, 0);
        for (int x = -8; x <= 8; ++x) {
            byte_bounded.record(event(protocol, "map_chunk", 10 + x, column(raw, x, 0)));
        }
        finish_meshes(byte_bounded);
        snapshot = byte_bounded.snapshot("world-connection");
        require(snapshot->chunks.size() == 3 && snapshot->bytes <= 768 * 1024 && snapshot->chunk(-1, 0) && snapshot->chunk(0, 0) && snapshot->chunk(1, 0),
            "The byte budget must retain nearby raw columns independently of geometry allocation.");
        const auto builds = snapshot->mesh_rebuilds;
        for (int repeat = 0; repeat < 16; ++repeat) {
            byte_bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 2, 0)));
            byte_bounded.poll();
        }
        snapshot = byte_bounded.snapshot("world-connection");
        require(snapshot->pending_meshes == 0 && snapshot->mesh_rebuilds == builds,
            "Repeated unretained arrivals beside a retained column must not cause neighbor remesh thrashing.");
    }
}

void check_known_packs_and_bounds() {
    for (int protocol : {769, 772}) {
        const auto source = fixture(protocol);
        const auto definition = m1tmc::get_protocol_definition(protocol);
        vector<byte> omitted;
        text(omitted, "minecraft:dimension_type");
        integer(omitted, 1);
        text(omitted, "minecraft:overworld");
        omitted.push_back(byte{0});
        WorldTracker unknown;
        unknown.record(registry(protocol, omitted));
        unknown.record(event(protocol, "login", 2, payload(source, "login")));
        require(!unknown.snapshot("world-connection")->dimension.available, "Omitted dimension NBT must remain unavailable without verified pack negotiation.");
        WorldTracker known;
        vector<byte> packs;
        integer(packs, 1);
        text(packs, "minecraft");
        text(packs, "core");
        text(packs, std::string(definition->chunks->core_version));
        auto offer = registry(protocol, packs);
        offer.original.identifier = definition->chunks->known_pack_offer;
        known.record(offer);
        offer.original.context.direction = m1tmc::PacketDirection::ClientToServer;
        offer.original.identifier = definition->chunks->known_pack_reply;
        known.record(offer);
        known.record(registry(protocol, omitted));
        known.record(event(protocol, "login", 2, payload(source, "login")));
        require(known.snapshot("world-connection")->dimension.available && !known.snapshot("world-connection")->dimension.transmitted,
            "An exact observed built-in pack agreement may resolve omitted vanilla bounds with explicit provenance.");
        auto invalid_registry = payload(source, "registry");
        const vector<byte> height_name{byte{3}, byte{0}, byte{6}, byte{'h'}, byte{'e'}, byte{'i'}, byte{'g'}, byte{'h'}, byte{'t'}};
        const auto height = std::search(invalid_registry.begin(), invalid_registry.end(), height_name.begin(), height_name.end());
        require(height != invalid_registry.end(), "Fixture must contain the transmitted height tag.");
        std::fill(height + height_name.size(), height + height_name.size() + 4, byte{0});
        known.record(registry(protocol, invalid_registry));
        known.record(event(protocol, "login", 2, payload(source, "login")));
        require(!known.snapshot("world-connection")->dimension.available, "Known-pack data must never override an explicitly transmitted invalid dimension.");
        WorldTracker bounded({1, 2, 1024 * 1024, 128});
        seed(bounded, source);
        const auto started = std::chrono::steady_clock::now();
        for (int x = 0; x < 5; ++x) {
            auto chunk = payload(source, "chunk");
            chunk[0] = chunk[1] = chunk[2] = byte{0};
            chunk[3] = static_cast<byte>(x);
            bounded.record(event(protocol, "map_chunk", x + 3, std::move(chunk)));
        }
        bounded.poll();
        const auto snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunks.size() == 2 && snapshot->bytes <= 1024 * 1024 && snapshot->evicted == 3, "Retention must obey both chunk and byte limits.");
        require(snapshot->chunks.front()->mesh->limited && snapshot->chunks.front()->mesh->faces.size() <= 128, "Geometry truncation must be explicit while full block data remains accessible.");
        seed(bounded, source, "next-connection");
        require(!bounded.snapshot("world-connection"), "Session retention must also remain bounded.");
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        std::cout << "Bounded five-column fixture preparation for protocol " << protocol << ": " << elapsed << " ms\n";
    }
    WorldTracker unsupported;
    unsupported.record(event(775, "map_chunk", 1, {}));
    require(unsupported.snapshot("world-connection")->message.find("not implemented") != std::string::npos, "Unsupported registered protocols must report their boundary without guessing a chunk layout.");
}

}

int main() {
    try {
        check_full_column(769);
        check_full_column(772);
        check_known_packs_and_bounds();
        check_chunk_boundaries();
        check_movement_retention(769);
        check_movement_retention(772);
        check_mesh_updates_and_pressure();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
