// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/EntityTracker.hpp"
#include "research/WorldTracker.hpp"

#include <deque>

namespace m1tmc {

struct WorldTargetResult;

struct WorldActivityEntry {
    std::uint64_t id = 0;
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world = 0;
    std::uint64_t world_sequence = 0;
    std::string world_source;
    std::string dimension;
    std::string kind;

    std::uint64_t sequence = 0;
    std::uint64_t last_sequence = 0;
    std::int64_t elapsed_us = 0;
    std::int64_t last_elapsed_us = 0;
    std::int64_t timestamp_unix_us = 0;
    std::int64_t last_timestamp_unix_us = 0;

    PacketDirection direction = PacketDirection::ServerToClient;
    PlayPacketOrigin origin = PlayPacketOrigin::Received;
    std::int32_t packet_id = 0;
    std::string packet_name;

    std::optional<std::int32_t> entity;
    std::uint64_t lifetime = 0;
    std::optional<EntityPosition> position;
    std::optional<WorldBlockPosition> block;
    std::optional<std::uint16_t> previous_state;
    std::optional<std::uint16_t> current_state;
    std::uint64_t loaded_sequence = 0;
    std::uint64_t loss_epoch = 0;
    nlohmann::json action_details;
    std::uint64_t observations = 1;

    bool movement() const { return kind == "position"; }
    std::uint64_t source_sequence() const;
    bool is_source_packet(const PlayPacketEvent& packet) const;
};

struct WorldActivitySnapshot {
    std::string session;
    std::uint64_t protocol_generation = 0;
    std::uint64_t revision = 0;
    std::uint64_t observations = 0;
    std::uint64_t coalesced = 0;
    std::uint64_t omitted_movement = 0;
    std::uint64_t evicted = 0;
    std::uint64_t dispatcher_drops = 0;
    std::uint64_t dispatcher_failures = 0;
    std::uint64_t evicted_sessions = 0;

    std::vector<WorldActivityEntry> entries;
};

struct WorldActivityLimits {
    std::size_t sessions = 2;
    std::size_t discrete = 1536;
    std::size_t movement = 256;
    std::size_t movement_per_second = 32;
    std::size_t completed_regions = 32;
    std::size_t client_inputs = 32;
};

enum class WorldPickPhase { Idle, Waiting, Observed, Disarming, Cancelled, Unavailable };

struct WorldPickBinding {
    std::uint64_t request = 0;
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t protocol_generation = 0;
    std::string dimension;
    std::uint64_t world_sequence = 0;
    std::uint64_t loss_epoch = 0;
    std::uint64_t after_sequence = 0;

    bool region = false;
    bool persistent_input = false;
    bool entity = false;
    bool block_or_entity = false;

    bool queues_targets() const { return entity || block_or_entity; }
};

struct WorldPickCorner {
    WorldBlockPosition position{};
    std::optional<WorldActivityEntry> interaction;

    ViewpointEvidence position_evidence;
    ViewpointEvidence orientation_evidence;
    ViewpointEvidence continuity_evidence;
    std::string eye_evidence;
    std::string geometry;
    double distance = 0;
    std::uint64_t chunk_lifetime = 0;
    std::uint64_t observation_sequence = 0;
    std::optional<std::uint16_t> state;
    bool client_camera = false;
};

struct WorldPickRegion {
    std::uint64_t input_sequence = 0;
    std::array<std::optional<WorldPickCorner>, 2> corners{};
};

struct WorldPickInput {
    std::uint64_t sequence = 0;
    std::shared_ptr<const WorldTargetResult> target;
};

enum class WorldInputReadiness { WaitingForAgent, Preparing, HookUnavailable, CommunicationUnavailable, ContextUnavailable, Ready };

struct WorldInputStatus {
    WorldInputReadiness readiness = WorldInputReadiness::WaitingForAgent;
    std::string diagnostic;
};

struct WorldPickSnapshot {
    WorldPickBinding binding;
    WorldPickPhase phase = WorldPickPhase::Idle;
    std::optional<WorldActivityEntry> target;
    std::string message;
    std::array<std::optional<WorldPickCorner>, 2> corners{};

    bool client_input = false;
    bool capture_pending = false;
    std::uint64_t dropped_input = 0;
    std::uint64_t input_sequence = 0;
    std::shared_ptr<const WorldTargetResult> client_target = {};
    std::deque<WorldPickRegion> completed_regions = {};
    std::deque<WorldPickInput> client_inputs = {};
    WorldInputStatus input_status = {};
};

class WorldActivity {
public:
    explicit WorldActivity(WorldActivityLimits limits = {});

    void record(const PlayPacketEvent& event);
    void record(const WorldBlockObservation& event);
    std::shared_ptr<const WorldActivitySnapshot> snapshot(const std::string& session, std::uint64_t protocol_generation, std::uint64_t dispatcher_drops = 0, std::uint64_t dispatcher_failures = 0) const;

    std::expected<void, std::string> arm_pick(WorldPickBinding binding);
    void cancel_pick(std::uint64_t request, const std::string& reason);
    WorldPickSnapshot pick_snapshot() const;

    void set_input_status(std::uint64_t request, WorldInputStatus status);
    void set_client_input(std::uint64_t request, bool available, bool pending = false, std::uint64_t dropped = 0);
    void disarm_client_input(std::uint64_t request, const std::string& reason);
    void acknowledge_selections(std::uint64_t request, std::uint64_t through_sequence);

    bool capture_client_target(std::uint64_t request, std::uint64_t sequence, WorldTargetResult result);
    std::expected<void, std::string> capture_look_corner(std::uint64_t request, const WorldTargetResult& result, std::size_t expected_corners, std::uint64_t after_sequence);

private:
    struct State {
        WorldActivitySnapshot counters;
        std::deque<WorldActivityEntry> entries;
        std::size_t movements = 0;
        std::int64_t movement_window = 0;
        std::size_t window_entries = 0;
        std::uint64_t touched = 0;
        mutable std::shared_ptr<const WorldActivitySnapshot> published;
    };

    void append(WorldActivityEntry entry);

    void consider_pick(const WorldActivityEntry& entry);
    std::expected<void, std::string> capture_corner(WorldPickCorner corner, std::uint64_t after_sequence);
    void cancel_pick_locked(const std::string& reason);

    WorldActivityLimits limits;
    std::map<std::string, State> states;
    std::uint64_t next_id = 0;
    std::uint64_t touched = 0;
    std::uint64_t evicted_sessions = 0;

    mutable std::mutex mutex;

    WorldPickSnapshot pick;
    std::optional<std::int64_t> last_region_attempt;
};

}
