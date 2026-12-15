// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/ChunkPacketDecoder.hpp"
#include "research/WorldChunks.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stop_token>
#include <string_view>

namespace m1tmc {

struct WorldBlockEnvironment {
    std::optional<std::uint16_t> biome;
    std::optional<unsigned> sky_light;
    std::optional<unsigned> block_light;
    std::optional<WorldBlockEntity> block_entity;
};

struct WorldSnapshot {
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t revision = 0;
    std::uint64_t observation_sequence = 0;
    std::uint64_t world = 0;
    std::uint64_t dimension_sequence = 0;
    std::uint64_t protocol_generation = 0;
    std::uint64_t loss_epoch = 0;

    std::uint64_t rejected = 0;
    std::uint64_t evicted = 0;
    std::uint64_t ignored_updates = 0;
    std::uint64_t decoded_chunks = 0;
    std::uint64_t server_unloads = 0;
    std::uint64_t not_retained = 0;
    std::uint64_t metadata_discards = 0;
    std::uint64_t block_updates = 0;

    std::uint64_t mesh_rebuilds = 0;
    std::uint64_t mesh_evictions = 0;
    std::uint64_t mesh_microseconds = 0;
    std::uint64_t maximum_mesh_microseconds = 0;

    std::size_t loaded_chunks = 0;
    std::size_t retained_chunks = 0;
    std::size_t resource_limited_chunks = 0;
    std::size_t pending_meshes = 0;
    std::size_t deferred_meshes = 0;

    WorldDimension dimension;
    std::string world_name;
    std::string release;
    std::string message = "Waiting for observed dimension data";

    WorldChunks chunks;
    std::size_t bytes = 0;
    std::size_t mesh_bytes = 0;

    WorldBlockEnvironment environment(std::int32_t x, std::int32_t y, std::int32_t z) const;
    const WorldChunk* chunk(std::int32_t x, std::int32_t z) const;
    std::optional<std::uint16_t> block(std::int32_t x, std::int32_t y, std::int32_t z) const;
};

using WorldBlockPosition = std::array<std::int32_t, 3>;

struct WorldBlockRegion {
    WorldBlockPosition minimum;
    WorldBlockPosition maximum;

    static WorldBlockRegion from_corners(const WorldBlockPosition& first, const WorldBlockPosition& second);
    std::array<std::uint64_t, 3> dimensions() const;
    std::optional<std::uint64_t> volume() const;
    bool contains(double x, double y, double z) const;
    bool operator==(const WorldBlockRegion&) const = default;
};

struct WorldRegionSummary {
    std::shared_ptr<const WorldSnapshot> source;
    WorldBlockRegion region;
    std::uint64_t known = 0;
    std::uint64_t air = 0;
    std::map<std::uint16_t, std::uint64_t> states;
    bool cancelled = false;
};

WorldRegionSummary summarize_world_region(std::shared_ptr<const WorldSnapshot> source, const WorldBlockRegion& region, std::stop_token stop = {});
WorldRegionSummary summarize_world_region_with_cancellation(std::shared_ptr<const WorldSnapshot> source, const WorldBlockRegion& region, const std::function<bool()>& cancellation_requested);

struct WorldBlockQuery {
    std::string name;
    std::map<std::string, std::string> properties;
    std::optional<std::uint16_t> state;
    std::optional<WorldBlockPosition> position;

    bool operator==(const WorldBlockQuery&) const = default;
};

struct WorldChunkMatches {
    std::int32_t x;
    std::int32_t z;
    std::uint64_t sequence;
    std::uint64_t loaded_sequence;
    std::size_t count = 0;
    std::vector<WorldBlockPosition> positions;
    std::optional<WorldBlockRegion> bounds = {};
};

struct WorldBlockSearch {
    static constexpr std::size_t maximum_positions = 32 * 1024 * 1024;

    std::shared_ptr<const WorldSnapshot> source;
    std::shared_ptr<const BlockStateMapping> mapping;
    WorldBlockQuery query;
    std::vector<std::shared_ptr<const WorldChunkMatches>> chunks;
    std::size_t scanned = 0;
    bool cancelled = false;
    bool limited = false;
};

bool same_world_source(const WorldSnapshot& left, const WorldSnapshot& right);
bool same_world_blocks(const WorldSnapshot& left, const WorldSnapshot& right);
WorldBlockSearch search_world_blocks(std::shared_ptr<const WorldSnapshot> source, std::shared_ptr<const BlockStateMapping> mapping, const WorldBlockQuery& query, std::shared_ptr<const WorldBlockSearch> previous = {}, std::stop_token stop = {});

struct WorldBlockChange {
    WorldBlockPosition position{};
    std::uint16_t previous = 0;
    std::uint16_t current = 0;
    std::uint64_t loaded_sequence = 0;
};

struct WorldBlockAction {
    WorldBlockPosition position{};
    std::string kind;
    std::string phase;
    nlohmann::json details;
};

struct WorldBlockObservation {
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world = 0;
    std::uint64_t dimension_sequence = 0;
    std::uint64_t loss_epoch = 0;
    std::string dimension;
    std::string release;

    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    std::int64_t timestamp_unix_us = 0;
    std::int32_t packet_id = 0;
    std::string packet_name;

    std::vector<WorldBlockChange> changes;
    std::shared_ptr<const BlockStateMapping> mapping;
    std::optional<WorldBlockAction> action;
};

bool current_world_block_observation(const WorldSnapshot& world, const WorldBlockObservation& event, const WorldBlockChange& change);

struct WorldTrackerLimits {
    std::size_t sessions = 2;
    std::size_t chunks = 0;
    std::size_t bytes = 1024 * 1024 * 1024;
    std::size_t faces_per_chunk = 32768;
    std::size_t mesh_bytes = 256 * 1024 * 1024;
};

class WorldTracker {
public:
    using Observer = std::function<void(WorldBlockObservation)>;

    explicit WorldTracker(WorldTrackerLimits limits = {}, Observer observer = {});

    void record(const PlayPacketEvent& event);
    void record_loss();
    void poll();
    void stop();

    std::shared_ptr<const WorldSnapshot> snapshot(const std::string& session) const;

private:
    using Coordinate = std::pair<std::int32_t, std::int32_t>;

    struct State {
        WorldSnapshot view;
        std::optional<WorldDimension> interrupted_dimension;
        bool chunks_changed = true;

        std::vector<WorldDimension> dimensions;
        std::vector<std::byte> inline_dimension;
        std::optional<std::uint32_t> biome_count;
        std::vector<std::uint16_t> biome_ids;

        std::map<Coordinate, std::shared_ptr<const WorldChunk>> chunks;
        struct PendingLight {
            std::uint64_t sequence = 0;
            WorldLighting lighting;
        };

        std::map<Coordinate, PendingLight> pending_light;
        std::map<Coordinate, std::uint64_t> dirty;
        std::map<Coordinate, std::size_t> deferred;
        std::uint64_t mesh_ticket = 0;
        std::uint64_t mesh_pass = 0;
        std::optional<Coordinate> center;

        std::set<std::string> offered_core;
        bool known_core = false;

        std::uint64_t touched = 0;
    };

    void apply_loss();
    void publish(State& state);
    void reset(State& state, const std::string& message, bool registry);

    void configure(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, bool known_packs);
    void enter_world(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, bool login);
    void record_play(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, std::string_view name, WorldBlockObservation& observed);
    void record_environment(State& state, const PlayPacketEvent& event, const ChunkPacketLayout& layout, std::string_view name);
    void record_block_updates(State& state, const PlayPacketEvent& event, const ChunkPacketLayout& layout, bool section, WorldBlockObservation& observed);

    std::vector<Coordinate> mesh_candidates(State& state);
    bool nearer(const State& state, Coordinate left, Coordinate right) const;
    void remesh(State& state, Coordinate coordinate, const ChunkPacketLayout& layout);
    void replace(State& state, WorldChunk chunk, bool neighbors = true);
    void trim(State& state, std::optional<Coordinate> incoming);
    void queue_mesh(State& state, Coordinate coordinate);

    WorldTrackerLimits limits;
    Observer observer;
    std::map<std::string, State> states;
    std::uint64_t touched = 0;

    std::string mesh_session;

    std::atomic<std::uint64_t> loss_epoch{0};
    std::stop_source cancellation;
    std::uint64_t applied_loss = 0;

    mutable std::mutex published_mutex;
    std::map<std::string, std::shared_ptr<const WorldSnapshot>> published;
};

}
