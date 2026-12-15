// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"

#include <algorithm>
#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <thread>

namespace m1tmc::test::world_tracker {

namespace {

std::shared_ptr<m1tmc::WorldChunk> region_chunk() {
    auto chunk = std::make_shared<m1tmc::WorldChunk>();
    chunk->x = -1;
    chunk->z = -1;
    chunk->min_y = -64;
    chunk->height = 384;
    chunk->status = WorldChunkStatus::Decoded;
    chunk->blocks.resize(384 * 256, 0);
    chunk->blocks[255] = 1;

    return chunk;
}

std::shared_ptr<m1tmc::WorldSnapshot> region_snapshot() {
    auto source = std::make_shared<m1tmc::WorldSnapshot>();
    source->protocol = 769;
    const auto left = region_chunk();

    auto right = std::make_shared<m1tmc::WorldChunk>(*left);
    right->x = 0;
    right->blocks[240] = 9;
    source->chunks = {left, right};

    return source;
}

}

void check_region_bounds_known_air_and_unload() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;

    auto source = region_snapshot();
    const auto left = source->chunks.front();
    const auto right = source->chunks.back();
    const WorldBlockRegion bounds{{-1, -64, -1}, {0, -63, 0}};
    auto summary = m1tmc::summarize_world_region(source, bounds);

    require(bounds.volume() == 8 && bounds.dimensions() == std::array<std::uint64_t, 3>{2, 2, 2}, "Region dimensions must include both corners across zero and chunk boundaries.");
    require(
        summary.known == 4 &&
        summary.air == 2 &&
        summary.states.at(1) == 1 &&
        summary.states.at(9) == 1,
        "Regions must distinguish unobserved cells from known air and count exact observed states."
    );
    require(
        bounds.contains(-0.5, -63.5, -0.5) &&
        !bounds.contains(1, -63.5, -0.5) &&
        !bounds.contains(0, std::numeric_limits<double>::quiet_NaN(), 0),
        "Entity inclusion must use the cuboid's inclusive block corners and exclusive outer faces."
    );

    auto unloaded = std::make_shared<WorldChunk>(*right);
    unloaded->status = WorldChunkStatus::Unloaded;
    source->chunks = {left, unloaded};
    summary = m1tmc::summarize_world_region(source, bounds);

    require(
        summary.known == 2 &&
        summary.air == 1 &&
        !summary.states.contains(9),
        "Server unloads must remove current region contents rather than preserve stale types."
    );
}

void check_sparse_region_volume_and_overflow() {
    using m1tmc::WorldBlockRegion;

    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    const WorldBlockRegion huge{{-30000000, -64, -30000000}, {30000000, 319, 30000000}};
    const auto started = std::chrono::steady_clock::now();
    const auto summary = m1tmc::summarize_world_region(source, huge);

    require(huge.volume() && summary.known == left->blocks.size(), "Large regions must scan retained observations only, without allocating their volume.");

    std::cout << "Large sparse region: " << *huge.volume() << " cells, " << summary.known << " observed, "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count() << " ms\n";
    const WorldBlockRegion overflow{{INT32_MIN, INT32_MIN, INT32_MIN}, {INT32_MAX, INT32_MAX, INT32_MAX}};

    require(!overflow.volume(), "Extreme region volumes must not overflow their counters.");
}

void check_region_cancellation_discards_partial_counts() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;
    using m1tmc::WorldSnapshot;

    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    const WorldBlockRegion huge{{-30000000, -64, -30000000}, {30000000, 319, 30000000}};
    std::stop_source stop;
    stop.request_stop();
    const auto cancelled = m1tmc::summarize_world_region(source, huge, stop.get_token());

    require(
        cancelled.cancelled &&
        cancelled.known == 0 &&
        cancelled.air == 0 &&
        cancelled.states.empty(),
        "Cancelled region inspection must not publish partial counts."
    );

    const auto complete = m1tmc::summarize_world_region(source, huge);

    require(!complete.cancelled && complete.known > 256, "The fixture must contain more than one row of observed blocks.");

    unsigned checks = 0;
    const auto interrupted = m1tmc::summarize_world_region_with_cancellation(source, huge, [&] {
        return ++checks == 4;
    });

    require(
        checks == 4 &&
        interrupted.cancelled &&
        interrupted.known == 0 &&
        interrupted.air == 0 &&
        interrupted.states.empty(),
        "Cancellation after scanning the first row must discard every partial count."
    );
    require(interrupted.source == source && interrupted.region == huge, "Cancelled results must retain their source and requested region.");

    unsigned completed_checks = 0;
    m1tmc::summarize_world_region_with_cancellation(source, huge, [&] {
        ++completed_checks;

        return false;
    });
    checks = 0;
    const auto late = m1tmc::summarize_world_region_with_cancellation(source, huge, [&] {
        return ++checks == completed_checks;
    });

    require(
        late.cancelled &&
        late.known == 0 &&
        late.air == 0 &&
        late.states.empty(),
        "Cancellation at final publication must also discard populated state counts."
    );
}

void check_complete_search_positions_and_bounds() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;

    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    m1tmc::WorldBlockQuery query;
    query.state = 0;

    require(m1tmc::search_world_blocks(source, {}, query).chunks[0]->count == 0, "Region air inspection must not change non-air search semantics.");

    auto solid = std::make_shared<WorldChunk>(*left);
    solid->blocks.assign(solid->blocks.size(), 1);
    source->chunks = {solid};
    query.state = 1;
    const auto matches = m1tmc::search_world_blocks(source, {}, query);

    require(
        matches.source == source &&
        matches.chunks[0]->count == 98304 &&
        matches.chunks[0]->positions.size() == 98304 &&
        matches.chunks[0]->bounds == WorldBlockRegion{{-16, -64, -16}, {-1, 319, -1}},
        "Complete results must retain their source and every matching position with full bounds."
    );

    const auto& positions = matches.chunks[0]->positions;

    for (std::size_t index = 0; index < positions.size(); ++index) {
        const m1tmc::WorldBlockPosition expected{
            -16 + static_cast<int32_t>(index % 16),
            -64 + static_cast<int32_t>(index / 256),
            -16 + static_cast<int32_t>(index / 16 % 16)
        };

        require(positions[index] == expected, "Enumeration must include every exact coordinate once, ordered by Y, Z and X for progressive consumers.");
    }
}

void check_live_block_search(int protocol) {
    const auto source = fixture(protocol);
    WorldTracker tracker;
    const auto* definition = m1tmc::get_protocol_definition(protocol);
    vector<byte> packs;
    integer(packs, 1);
    text(packs, "minecraft");
    text(packs, "core");
    text(packs, std::string(definition->minecraft_releases.front()));

    if (definition->chunks->known_pack_offer) {
        auto offer = registry(protocol, packs);
        offer.original.identifier = *definition->chunks->known_pack_offer;

        tracker.record(offer);
    }

    seed(tracker, source);

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    const auto mapping = m1tmc::builtin_block_states();
    m1tmc::WorldBlockQuery query;
    query.name = "diamond_ore";
    auto result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

    require(result.chunks.size() == 1 && result.chunks[0]->count == 0, "Initial packet fixture must contain no ore matches.");

    const auto* ore_states = mapping->states(protocol);
    const auto ore_state = std::find_if(ore_states->begin(), ore_states->end(), [](const auto& state) {
        return state.name == "minecraft:diamond_ore";
    });

    require(ore_state != ore_states->end(), "The observed release must identify diamond ore before preparing the update fixture.");

    const auto ore = static_cast<int>(ore_state - ore_states->begin());

    tracker.record(event(protocol, "block_change", 4, update(-44, 80, 88, ore)));

    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));

    require(result.chunks[0]->count == 1 && result.chunks[0]->positions.front() == m1tmc::WorldBlockPosition{-44, 80, 88}, "An actual block-change packet must add a version-correct name result.");

    tracker.record(event(protocol, "map_chunk", 5, column(payload(source, "chunk"), -2, 5)));
    tracker.record(event(protocol, "block_change", 6, update(-28, 80, 88, ore)));

    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));

    require(
        result.chunks.size() == 2 &&
        result.chunks[0]->count == 1 &&
        result.chunks[1]->count == 1,
        "Newly arriving chunk and block packets must extend the active search."
    );

    unload(tracker, protocol, -3, 5);
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));

    require(
        result.chunks.size() == 1 &&
        result.chunks[0]->count == 1 &&
        result.scanned == 0,
        "Server unloads must remove matches while reusing unchanged observed columns."
    );

    const auto* states = mapping->states(protocol);
    const auto door = std::find_if(states->begin(), states->end(), [](const auto& state) {
        return state.name == "minecraft:oak_door" && state.properties.at("open") == "true";
    });

    require(door != states->end(), "Every supported release must contain verified door properties.");

    tracker.record(event(protocol, "block_change", 10001, update(-28, 80, 88, static_cast<int>(door - states->begin()))));
    query.name = "minecraft:oak_door";
    query.properties = {{"open", "true"}};
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);

    require(result.chunks[0]->count == 1, "Door changes must be searchable by their exact observed properties.");

    tracker.record(event(protocol, "block_change", 10002, update(-28, 80, 88, 0)));

    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));

    require(result.chunks[0]->count == 0, "Breaking a block must remove its named search result.");
}

void check_block_search_updates_filters_and_cancellation() {
    using m1tmc::BlockStateMapping;
    using m1tmc::WorldBlockQuery;
    using m1tmc::WorldBlockSearch;
    using m1tmc::WorldChunk;
    using m1tmc::WorldSnapshot;

    const auto reports = m1tmc::test::world::synthetic_block_reports();
    const auto decoded = m1tmc::decode_block_state_reports(reports.dump());

    require(decoded.has_value(), "The synthetic search catalog must decode before exercising query behavior.");

    const auto mapping = std::make_shared<const BlockStateMapping>(*decoded);
    auto snapshot = std::make_shared<WorldSnapshot>();
    snapshot->session = "observed-source";
    snapshot->protocol = 769;
    snapshot->world = 3;
    snapshot->world_name = "minecraft:overworld";
    snapshot->dimension = {"minecraft:overworld", -64, 384, true};

    require(m1tmc::search_world_blocks({}, {}, {}).chunks.empty() && m1tmc::search_world_blocks(snapshot, {}, {}).chunks.empty(), "Missing and empty observations must return no fabricated results.");

    auto left = region_chunk();
    left->sequence = 20;
    left->loaded_sequence = 19;
    left->blocks[255] = 9;
    left->blocks[256 + 255] = 10;

    auto right = std::make_shared<WorldChunk>(*left);
    right->x = 0;
    right->blocks[240] = 9;
    snapshot->chunks = {left, right};

    auto partial = std::make_shared<WorldChunk>(*left);
    partial->blocks.pop_back();

    auto unavailable = std::make_shared<WorldSnapshot>(*snapshot);
    unavailable->chunks = {partial};

    require(m1tmc::search_world_blocks(unavailable, mapping, {}).chunks.empty(), "Incomplete chunk arrays must not be searched as complete observations.");

    partial->status = WorldChunkStatus::ResourceLimited;
    partial->blocks = left->blocks;

    require(m1tmc::search_world_blocks(unavailable, mapping, {}).chunks.empty(), "Unavailable retained data must not contribute matching positions.");

    WorldBlockQuery query;
    query.name = "diamond_ore";
    auto result = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(
        result.chunks.size() == 2 &&
        result.chunks[0]->count == 1 &&
        result.chunks[1]->count == 2 &&
        result.chunks[0]->positions.front() == m1tmc::WorldBlockPosition{-1, -64, -1},
        "Name search must include underground blocks and negative chunk boundaries using actual observed arrays."
    );

    const auto cached = std::make_shared<const WorldBlockSearch>(result);

    auto unchanged = std::make_shared<WorldSnapshot>(*snapshot);
    unchanged->revision++;
    result = m1tmc::search_world_blocks(unchanged, mapping, query, cached);

    require(result.scanned == 0 && result.chunks[0] == cached->chunks[0], "Mesh-only snapshots must reuse complete per-chunk results without scanning block arrays.");

    auto changed = std::make_shared<WorldChunk>(*left);
    changed->blocks[255] = 1;
    changed->sequence++;
    {
        auto chunks = unchanged->chunks.values();
        chunks[0] = changed;
        unchanged->chunks = std::move(chunks);
    }

    result = m1tmc::search_world_blocks(unchanged, mapping, query, cached);

    require(
        result.chunks[0]->count == 0 &&
        result.scanned == changed->blocks.size() &&
        result.chunks[1] == cached->chunks[1],
        "Updates must rescan only changed columns while retaining unchanged search results."
    );

    query = {};
    query.name = "door";
    query.properties = {{"open", "true"}};
    result = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(result.chunks[0]->count == 1 && result.chunks[0]->positions[0][1] == -63, "Property filters must use exact observed states rather than block names alone.");

    query = {};
    query.position = m1tmc::WorldBlockPosition{0, -64, -1};
    result = m1tmc::search_world_blocks(snapshot, {}, query);

    require(
        result.scanned == 1 &&
        result.chunks.size() == 1 &&
        result.chunks[0]->count == 1,
        "Coordinate search must work without metadata and read just the observed coordinate."
    );

    query.position = m1tmc::WorldBlockPosition{16, -64, -1};

    require(m1tmc::search_world_blocks(snapshot, {}, query).chunks.empty(), "Unknown terrain must never be treated as matching air or blocks.");

    query = {};
    query.state = 9;
    result = m1tmc::search_world_blocks(snapshot, {}, query);

    require(result.chunks[0]->count == 1, "Exact numeric search must remain usable without name metadata.");

    query.state = 0;

    require(m1tmc::search_world_blocks(snapshot, {}, query).chunks[0]->count == 0, "Air is known but must not become a selectable non-air search result.");

    query.state = 1;
    changed->blocks.assign(384 * 256, 1);
    unchanged->chunks = {changed};
    result = m1tmc::search_world_blocks(unchanged, mapping, query);

    require(result.chunks[0]->count == 384 * 256 && result.chunks[0]->positions.size() == 384 * 256, "Counts and positions must enumerate all observed matches.");

    auto unloaded = std::make_shared<WorldChunk>(*changed);
    unloaded->status = WorldChunkStatus::Unloaded;
    unchanged->chunks = {unloaded};

    require(m1tmc::search_world_blocks(unchanged, mapping, query).chunks.empty(), "Unloaded columns must not contribute stale matches.");

    auto reconnected = *snapshot;
    reconnected.session = "new-connection";

    require(!m1tmc::same_world_source(*snapshot, reconnected), "Search source identity must reject reconnects.");

    reconnected = *snapshot;
    reconnected.release = "1.21.99";

    require(!m1tmc::same_world_source(*snapshot, reconnected), "Release identity changes must invalidate named search results.");

    reconnected = *snapshot;
    ++reconnected.world;

    require(!m1tmc::same_world_source(*snapshot, reconnected), "Dimension lifetimes must invalidate prior results.");

    reconnected = *snapshot;
    ++reconnected.protocol_generation;

    require(!m1tmc::same_world_source(*snapshot, reconnected), "Protocol-generation changes must invalidate search ownership.");

    auto next_source = std::make_shared<WorldSnapshot>(reconnected);
    query.name = "diamond_ore";
    query.state.reset();
    auto fresh = m1tmc::search_world_blocks(next_source, mapping, query, cached);

    require(fresh.scanned == left->blocks.size() + right->blocks.size(), "A new source must never reuse prior session/generation result caches.");

    next_source->protocol = 772;
    fresh = m1tmc::search_world_blocks(next_source, mapping, query);

    require(fresh.chunks[0]->count == 0 && fresh.chunks[1]->count == 0, "The same raw state IDs in another protocol must use that protocol's own mapping.");

    query = {};
    query.state = 1;
    std::stop_source cancellation;
    cancellation.request_stop();

    require(m1tmc::search_world_blocks(snapshot, mapping, query, {}, cancellation.get_token()).cancelled, "Cancelled search must not publish a completed result.");

    m1tmc::WorldChunks::Storage chunks;

    for (int x = 0; x < 300; ++x) {
        auto chunk = std::make_shared<WorldChunk>(*changed);
        chunk->x = x;
        chunks.push_back(std::move(chunk));
    }

    snapshot->chunks = std::move(chunks);
    const auto started = std::chrono::steady_clock::now();
    result = m1tmc::search_world_blocks(snapshot, {}, query);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();

    require(result.chunks.size() == 300 && result.scanned == 300 * 384 * 256, "Hundreds of columns must be scanned directly without manufacturing smaller terrain chunks.");

    for (const auto& matches : result.chunks) {
        require(matches->count == 384 * 256 && matches->positions.size() == matches->count, "Every chunk must enumerate all matches, including those beyond the former sample limit.");
    }

    std::cout << "Synthetic 300-column search: " << result.scanned << " states in " << elapsed << " ms\n";
    const auto previous = std::make_shared<const m1tmc::WorldBlockSearch>(std::move(result));
    auto larger = std::make_shared<m1tmc::WorldSnapshot>(*snapshot);
    m1tmc::WorldChunks::Storage expanded(snapshot->chunks.begin(), snapshot->chunks.end());

    while (expanded.size() * changed->blocks.size() <= m1tmc::WorldBlockSearch::maximum_positions) {
        auto extra = std::make_shared<WorldChunk>(*changed);
        extra->x = static_cast<int>(expanded.size());
        expanded.push_back(std::move(extra));
    }

    larger->chunks = std::move(expanded);
    const auto limited = m1tmc::search_world_blocks(larger, {}, query, previous);

    require(limited.limited && limited.chunks.empty(), "Reused and newly scanned positions must share the limit without publishing a partial selection.");

    std::stop_source running;
    auto pending = std::async(std::launch::async, [snapshot, query, token = running.get_token()] {
        return m1tmc::search_world_blocks(snapshot, {}, query, {}, token);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto stopped = std::chrono::steady_clock::now();
    running.request_stop();

    require(pending.get().cancelled, "Stopping a running large search must reject its partial result.");

    std::cout << "Cancellation response: " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopped).count()
              << " ms\n";
}

void check_search_during_world_observation() {
    const auto fixture_data = fixture(769);
    const auto raw = payload(fixture_data, "chunk");
    WorldTracker tracker;
    seed(tracker, fixture_data);

    for (int x = 0; x < 300; ++x) {
        tracker.record(event(769, "map_chunk", 3 + x, column(raw, x, 5)));
    }

    tracker.record(event(769, "block_change", 400, update(4, 80, 88, 9)));

    const auto source = tracker.snapshot("world-connection");
    m1tmc::WorldBlockQuery query;
    std::promise<void> started;
    auto ready = started.get_future();
    auto searching = std::async(std::launch::async, [source, query, signal = std::move(started)]() mutable {
        signal.set_value();

        return m1tmc::search_world_blocks(source, {}, query);
    });
    ready.wait();

    tracker.record(event(769, "block_change", 401, update(4, 80, 88, 0)));
    tracker.record(event(769, "map_chunk", 402, column(raw, 1, 5)));
    unload(tracker, 769, 2, 5);
    const auto current = tracker.snapshot("world-connection");

    require(
        current->block(4, 80, 88) == 0 &&
        current->chunk(1, 5)->sequence == 402 &&
        current->chunk(1, 5)->loaded_sequence == source->chunk(1, 5)->loaded_sequence &&
        !current->block(36, 80, 88),
        "Observation must publish block changes, replacements and removals while an immutable World search runs independently."
    );

    const auto previous = std::make_shared<const m1tmc::WorldBlockSearch>(searching.get());

    require(
        !previous->cancelled &&
        previous->source == source &&
        previous->source->block(4, 80, 88) == 9 &&
        previous->chunks.size() == 300,
        "Concurrent updates must leave a complete search bound to its original observation snapshot."
    );

    const auto& positions = previous->chunks.front()->positions;

    require(std::find(positions.begin(), positions.end(), m1tmc::WorldBlockPosition{4, 80, 88}) != positions.end(), "An earlier search must enumerate the old observed state rather than mixing in newer updates.");

    const auto refreshed = m1tmc::search_world_blocks(current, {}, query, previous);

    require(
        refreshed.chunks.size() == 299 &&
        refreshed.scanned == 2 * 384 * 256 &&
        refreshed.chunks[0] != previous->chunks[0] &&
        refreshed.chunks[1] != previous->chunks[1] &&
        refreshed.chunks[2] == previous->chunks[3],
        "Refreshing must rescan changed and replaced columns, omit removals and reuse all unaffected results."
    );

    for (const auto& matches : refreshed.chunks) {
        require(matches->positions.size() == matches->count, "Refresh after concurrent observation must preserve complete enumeration.");
    }

    tracker.record_loss();
    const auto lost = tracker.snapshot("world-connection");

    require(!m1tmc::same_world_source(*source, *lost) && m1tmc::search_world_blocks(lost, {}, query, previous).chunks.empty(), "Observation loss must invalidate old search ownership without restoring retained chunks.");
}

}
