// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"
#include "research/WorldGeometry.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <set>

namespace m1tmc::test::world_tracker {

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

        require(joined->chunk(-3, 5)->mesh->faces.size() == isolated - 16 * 384 && joined->chunk(-2, 5)->mesh->faces.size() == isolated - 16 * 384, "Adjacent decoded chunks must remove shared faces without rebuilding unrelated chunks.");

        const auto left_mesh = joined->chunk(-3, 5)->mesh;
        const auto right_mesh = joined->chunk(-2, 5)->mesh;

        tracker.record(event(protocol, "block_change", 5, update(-33, 0, 88, 0)));

        const auto pending = tracker.snapshot("world-connection");

        require(
            pending->pending_meshes == 2 &&
            pending->chunk(-3, 5)->mesh == left_mesh &&
            pending->chunk(-2, 5)->mesh == right_mesh,
            "A shared-edge edit must preserve both old meshes until their replacements are ready."
        );

        finish_meshes(tracker);
        const auto opened = tracker.snapshot("world-connection");

        require(
            opened->chunk(-3, 5)->mesh->faces.size() == left_mesh->faces.size() + 5 &&
            opened->chunk(-2, 5)->mesh->faces.size() == right_mesh->faces.size() + 1,
            "Removing a boundary block must expose the exact faces on both sides of the chunk edge."
        );

        tracker.record(event(protocol, "block_change", 6, update(-33, 0, 88, 1)));
        finish_meshes(tracker);
        vector<byte> unload;
        fixed(unload, 5, 4);
        fixed(unload, static_cast<uint64_t>(-2), 4);

        tracker.record(event(protocol, "unload_chunk", 5, unload));
        finish_meshes(tracker);

        require(tracker.snapshot("world-connection")->chunk(-3, 5)->mesh->faces.size() == isolated, "Unloading a neighbor must expose the retained chunk boundary again.");

        m1tmc::WorldTrackerLimits limits{1, 0, 2 * 1024 * 1024, 32768};
        limits.mesh_bytes = isolated * sizeof(m1tmc::WorldFace) + 2 * sizeof(m1tmc::WorldMesh);
        WorldTracker pressured(limits);
        seed(pressured, source);
        center(pressured, protocol, -3, 5);

        pressured.record(event(protocol, "map_chunk", 3, column(solid, -3, 5)));
        pressured.record(event(protocol, "map_chunk", 4, column(solid, 0, 5)));
        finish_meshes(pressured);

        require(pressured.snapshot("world-connection")->deferred_meshes == 1, "Actual mesh pressure must defer a distant loaded column.");

        auto empty = column(solid, -3, 5);
        vector<byte> encoded_size;
        integer(encoded_size, static_cast<int32_t>(sections.size()));
        const auto start = length_offset + encoded_size.size();

        for (int section = 0; section < 24; ++section) {
            const auto offset = start + section * (sections.size() / 24);
            empty[offset] = empty[offset + 1] = empty[offset + 3] = byte{0};
        }

        pressured.record(event(protocol, "map_chunk", 5, empty));
        finish_meshes(pressured);
        const auto recovered = pressured.snapshot("world-connection");

        require(
            recovered->deferred_meshes == 0 &&
            recovered->chunk(-3, 5)->mesh->faces.empty() &&
            recovered->chunk(0, 5)->mesh &&
            recovered->mesh_bytes <= limits.mesh_bytes,
            "Freed mesh storage must resume unrelated deferred work without moving the player, rebuilding blocked meshes repeatedly, or inventing air."
        );
    }
}

void check_large_view_coverage() {
    const auto source = fixture(772);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    center(tracker, 772, 0, 0);
    const auto started = std::chrono::steady_clock::now();

    for (int x = -16; x <= 16; ++x) {
        for (int z = -16; z <= 16; ++z) {
            tracker.record(event(772, "map_chunk", 3 + (x + 16) * 33 + z + 16, column(raw, x, z)));
        }
    }

    const auto decoded = std::chrono::steady_clock::now();
    double maximum_poll = 0;

    for (int attempt = 0; attempt < 4096 && tracker.snapshot("world-connection")->pending_meshes; ++attempt) {
        const auto before = std::chrono::steady_clock::now();
        tracker.poll();
        maximum_poll = std::max(maximum_poll, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
    }

    const auto view = tracker.snapshot("world-connection");
    std::size_t retained = 0;
    std::size_t meshed = 0;
    std::size_t faces = 0;

    for (const auto& chunk : view->chunks) {
        retained += chunk->status == WorldChunkStatus::Decoded;
        meshed += chunk->mesh != nullptr;
        faces += chunk->mesh ? chunk->mesh->faces.size() : 0;
    }

    std::cout << "33x33 full-column protocol fixture: " << retained << "/1089 retained, " << meshed << " meshed, " << faces << " faces, " << view->bytes
              << " block bytes, " << view->mesh_bytes << " mesh bytes; decode "
              << std::chrono::duration_cast<std::chrono::milliseconds>(decoded - started).count() << " ms, mesh "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - decoded).count() << " ms, maximum poll "
              << maximum_poll << " ms (CPU only)\n";

    require(
        retained == 1089 &&
        meshed == 1089 &&
        view->loaded_chunks == 1089 &&
        view->pending_meshes == 0 &&
        view->deferred_meshes == 0 &&
        view->evicted == 0 &&
        view->not_retained == 0,
        "Every successfully decoded loaded column beyond the old count limit must eventually be retained and meshed."
    );
    require(view->bytes <= 1024 * 1024 * 1024 && view->mesh_bytes <= 256 * 1024 * 1024, "Large views must remain within explicit data and actual geometry budgets.");

    const auto untouched = view->chunk(-16, -16);
    center(tracker, 772, 16, 16);
    tracker.poll();

    require(tracker.snapshot("world-connection")->chunk(-16, -16) == untouched, "Camera/player priority changes must not erase distant loaded state or reconstruct valid meshes.");

    unload(tracker, 772, 16, 16);
    auto current = tracker.snapshot("world-connection");

    require(
        current->loaded_chunks == 1088 &&
        current->retained_chunks == 1088 &&
        !current->block(256, 64, 256),
        "Only an authoritative unload removes an observed loaded column."
    );

    tracker.record(event(772, "respawn", 5000, respawn(source, 1, "minecraft:the_nether")));

    current = tracker.snapshot("world-connection");

    require(current->chunks.empty() && current->loaded_chunks == 0, "Dimension changes must invalidate the entire large view atomically.");
}

void check_mesh_progress() {
    const auto source = fixture(772);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    seed(tracker, source, "second-world");
    center(tracker, 772, 0, 0);

    for (int x = 0; x < 8; ++x) {
        tracker.record(event(772, "map_chunk", x + 3, column(raw, x, 0)));
    }

    tracker.record(event(772, "map_chunk", 3, raw, "second-world"));

    for (int frame = 0; frame < 64; ++frame) {
        tracker.record(event(772, "block_change", 20 + frame, update(3, -44, 8, frame % 2 ? 0 : 9)));
        tracker.poll();
    }

    const auto view = tracker.snapshot("world-connection");

    for (int x = 0; x < 8; ++x) {
        require(view->chunk(x, 0)->mesh != nullptr, "Continuous nearby changes must not starve older distant mesh jobs.");
    }

    require(tracker.snapshot("second-world")->chunk(-3, 5)->mesh != nullptr, "An active connection's mesh work must not starve another retained connection.");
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
        require(
            snapshot->bytes <= 1024 * 1024 * 1024 &&
            snapshot->mesh_bytes <= 256 * 1024 * 1024 &&
            snapshot->chunks.size() <= 289 + 128,
            "Raw blocks, meshes and unload records must obey independent bounds."
        );
    };

    for (int x = 0; x <= 12; ++x) {
        visit(x);
    }

    for (int x = 11; x >= 0; --x) {
        visit(x);
    }

    const auto snapshot = tracker.snapshot("world-connection");

    require(snapshot->decoded_chunks == 289 + 24 * 17 && snapshot->server_unloads == 24 * 17, "Decoded chunk packets, server unloads and actual local evictions must be separate counters.");

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    std::cout << "Protocol " << protocol << ": 697 full-column fixtures, 24 chunk-boundary crossings, zero local evictions in " << elapsed
              << " ms (CPU only)\n";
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

                require(changed->chunk(-3, 5)->mesh == old_mesh && changed->chunk(-2, 5)->mesh == neighbor, "Door-like repeated state changes, placement and breaking must keep both existing meshes visible while queued.");
                require(changed->pending_meshes == 1, "Interior block changes must coalesce into one rebuild without dirtying neighbors.");
            }

            const auto builds = before->mesh_rebuilds;
            tracker.poll();
            before = tracker.snapshot("world-connection");

            require(before->chunk(-3, 5)->mesh->sequence == before->chunk(-3, 5)->sequence, "Replacement geometry must identify the exact block observation used to build it.");
            require(
                before->chunk(-3, 5)->mesh != old_mesh &&
                before->chunk(-2, 5)->mesh == neighbor &&
                before->mesh_rebuilds == builds + 1,
                "Publishing a finished update must atomically replace only the affected mesh."
            );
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

        require(
            snapshot->retained_chunks == 9 &&
            snapshot->resource_limited_chunks == 8 &&
            snapshot->chunk(-4, 0) &&
            snapshot->chunk(4, 0),
            "Local pressure must retain the nearest columns rather than arrival order."
        );
        require(
            snapshot->mesh_bytes <= limits.mesh_bytes &&
            snapshot->mesh_rebuilds >= 2 &&
            snapshot->deferred_meshes == 7 &&
            snapshot->pending_meshes == 0,
            "Mesh pressure must defer distant geometry without repeated reconstruction or block eviction."
        );

        const auto settled_builds = snapshot->mesh_rebuilds;

        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }

        require(bounded.snapshot("world-connection")->mesh_rebuilds == settled_builds, "Memory-limited meshes must not be rebuilt repeatedly while conditions stay unchanged.");

        const auto visible_mesh = snapshot->chunk(0, 0)->mesh;

        bounded.record(event(protocol, "block_change", 90, update(4, -44, 8, 9)));

        require(bounded.snapshot("world-connection")->chunk(0, 0)->mesh == visible_mesh, "Even at the geometry limit a pending block edit must keep its old mesh.");

        bounded.poll();
        snapshot = bounded.snapshot("world-connection");

        require(
            snapshot->chunk(0, 0)->mesh &&
            snapshot->chunk(0, 0)->mesh != visible_mesh &&
            snapshot->mesh_evictions == 0,
            "Rebuilding an admitted mesh must not evict other geometry merely to reserve temporary work."
        );

        const auto evictions = snapshot->evicted;

        for (int repeat = 0; repeat < 32; ++repeat) {
            bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 100, 100)));
        }

        for (int x = 100; x < 400; ++x) {
            unload(bounded, protocol, x, 100);
        }

        snapshot = bounded.snapshot("world-connection");

        require(
            snapshot->evicted == evictions &&
            snapshot->not_retained >= 32 &&
            snapshot->server_unloads == 300 &&
            snapshot->chunks.size() <= 17 + 1 + 128,
            "Rejected distant arrivals and pruned unload records must not evict nearby blocks or inflate local eviction counts."
        );

        center(bounded, protocol, 4, 0);

        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }

        snapshot = bounded.snapshot("world-connection");

        require(
            snapshot->chunk(4, 0)->mesh &&
            snapshot->chunk(3, 0)->mesh &&
            snapshot->evicted == evictions,
            "Changing the observed player center must move the geometry budget without discarding retained blocks."
        );
        require(
            snapshot->mesh_rebuilds > settled_builds &&
            snapshot->mesh_evictions == 2 &&
            snapshot->mesh_bytes <= limits.mesh_bytes,
            "A stable center must not repeatedly evict and rebuild the same geometry."
        );

        WorldTracker byte_bounded({1, 64, 768 * 1024, 128});
        seed(byte_bounded, source);
        center(byte_bounded, protocol, 0, 0);

        for (int x = -8; x <= 8; ++x) {
            byte_bounded.record(event(protocol, "map_chunk", 10 + x, column(raw, x, 0)));
        }

        finish_meshes(byte_bounded);
        snapshot = byte_bounded.snapshot("world-connection");

        require(
            snapshot->retained_chunks == 3 &&
            snapshot->resource_limited_chunks == 14 &&
            snapshot->bytes <= 768 * 1024 &&
            snapshot->chunk(-1, 0) &&
            snapshot->chunk(0, 0) &&
            snapshot->chunk(1, 0),
            "The byte budget must retain nearby raw columns independently of geometry allocation."
        );

        const auto builds = snapshot->mesh_rebuilds;

        for (int repeat = 0; repeat < 16; ++repeat) {
            byte_bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 2, 0)));
            byte_bounded.poll();
        }

        snapshot = byte_bounded.snapshot("world-connection");

        require(snapshot->pending_meshes == 0 && snapshot->mesh_rebuilds == builds, "Repeated unretained arrivals beside a retained column must not cause neighbor remesh thrashing.");
    }
}

void check_chunk_and_session_retention_budgets(int protocol) {
    const auto source = fixture(protocol);
    WorldTracker bounded({1, 2, 1024 * 1024, 128});
    seed(bounded, source);
    const auto started = std::chrono::steady_clock::now();

    for (int x = 0; x < 5; ++x) {
        auto chunk = payload(source, "chunk");
        chunk[0] = chunk[1] = chunk[2] = byte{0};
        chunk[3] = static_cast<byte>(x);

        bounded.record(event(protocol, "map_chunk", x + 3, std::move(chunk)));
    }

    finish_meshes(bounded);
    const auto snapshot = bounded.snapshot("world-connection");

    require(
        snapshot->retained_chunks == 2 &&
        snapshot->resource_limited_chunks == 3 &&
        snapshot->bytes <= 1024 * 1024 &&
        snapshot->evicted == 3,
        "Retention must obey both chunk and byte limits."
    );
    require(std::any_of(snapshot->chunks.begin(), snapshot->chunks.end(), [](const auto& chunk) {
                return chunk->mesh && chunk->mesh->limited && chunk->mesh->faces.size() <= 128;
            }),
            "Geometry truncation must be explicit while full block data remains accessible.");
    seed(bounded, source, "next-connection");

    require(!bounded.snapshot("world-connection"), "Session retention must also remain bounded.");

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    std::cout << "Bounded five-column fixture preparation for protocol " << protocol << ": " << elapsed << " ms\n";
}

void check_geometry_boundary() {
    m1tmc::WorldChunk chunk;
    chunk.status = m1tmc::WorldChunkStatus::Decoded;
    chunk.height = 1;
    chunk.sequence = 17;
    chunk.blocks.resize(256);
    chunk.blocks[0] = 1;
    const auto& layout = *m1tmc::get_protocol_definition(772)->chunks;
    auto mesh = m1tmc::build_world_mesh(chunk, {}, layout, 3);

    require(
        mesh &&
        mesh->limited &&
        mesh->faces.size() == 3 &&
        mesh->sequence == 17,
        "Geometry construction must retain source identity and respect its explicit face budget."
    );

    std::stop_source cancelled;
    cancelled.request_stop();

    require(!m1tmc::build_world_mesh(chunk, {}, layout, 100, cancelled.get_token()), "Cancelled geometry calculations must not publish a partial mesh.");

    auto neighbor = chunk;
    neighbor.blocks.assign(256, 1);
    mesh = m1tmc::build_world_mesh(chunk, {&neighbor}, layout, 100);

    require(mesh && mesh->faces.size() == 5, "A known occupied neighbor must hide the shared face.");

    neighbor.status = m1tmc::WorldChunkStatus::Unloaded;
    mesh = m1tmc::build_world_mesh(chunk, {&neighbor}, layout, 100);

    require(
        mesh &&
        mesh->faces.size() == 6 &&
        (mesh->faces.front().side & 128),
        "An unloaded neighbor must remain an uncertain boundary, not confirmed solid or known air."
    );

    chunk.blocks.clear();

    require(!m1tmc::build_world_mesh(chunk, {}, layout, 100), "Incomplete decoded storage must be rejected before indexing it.");
}

}
