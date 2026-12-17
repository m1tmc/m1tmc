// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct StructuredPacket;
struct EntityViewpoint;

enum class EntityState { ReferenceOnly, Spawned, Removed, Superseded, WorldReset, EvidenceGap };

struct EntityPosition {
    double x = 0;
    double y = 0;
    double z = 0;

    std::uint64_t sequence = 0;
    std::uint64_t anchor_sequence = 0;
    std::int64_t elapsed_us = 0;
    PacketDirection direction = PacketDirection::ServerToClient;
    std::string packet_name;
    bool relative = false;
    std::chrono::steady_clock::time_point observed_at{};
    std::int64_t timestamp_unix_us = 0;
    std::int32_t packet_id = -1;
    std::chrono::steady_clock::time_point received_at{};
};

inline constexpr std::size_t MAXIMUM_ENTITY_OBSERVATIONS = 64;
inline constexpr std::size_t MAXIMUM_ENTITY_TEXTURE_BYTES = 4096;

struct EntitySkin {
    std::string value;
    std::uint64_t sequence = 0;
    bool stale = false;
    std::string issue;
    bool operator==(const EntitySkin&) const = default;
};

enum class EntityObservationGroup { Vitals, State, Effects, Equipment, Contents, Appearance, Relationships };

struct EntityObservationMeaning {
    EntityObservationGroup group = EntityObservationGroup::State;
    std::string label;
    std::string value;
    bool primary_identity = false;
};

struct EntityObservation {
    std::string value;
    std::string packet_name;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    bool stale = false;
    std::optional<EntityObservationMeaning> meaning = {};
    std::optional<std::int32_t> metadata_index = {};
    std::optional<std::int32_t> serializer_id = {};
    std::string serializer = {};
    std::string field_type = {};
};

struct EntityPose {
    std::int32_t value = 0;
    std::uint64_t sequence = 0;
    bool stale = false;
    bool operator==(const EntityPose&) const = default;
};

struct ViewpointEvidence {
    std::uint64_t sequence = 0;
    std::int64_t timestamp_unix_us = 0;
    std::int32_t packet_id = 0;
    PacketDirection direction = PacketDirection::ClientToServer;
    std::string packet_name;
};

struct PlayerOrientation {
    std::optional<double> yaw;
    std::optional<double> pitch;

    ViewpointEvidence position;
    ViewpointEvidence angles;
    ViewpointEvidence continuity;
    std::chrono::steady_clock::time_point observed_at;
    std::string issue;

    bool camera_elsewhere = false;
    bool riding = false;
    bool riding_unknown = false;
    bool crouch_intent = false;
    bool pose_intent_changed = false;

    std::optional<std::int32_t> pending_teleport;
    std::optional<std::int32_t> vehicle;
    bool needs_position = false;
    bool needs_angles = false;
    std::uint64_t correction_sequence = 0;
    std::chrono::steady_clock::time_point received_at{};
};

struct EntityRotation {
    std::optional<double> body_yaw;
    std::optional<double> head_yaw;
    std::optional<double> pitch;

    ViewpointEvidence body_evidence;
    ViewpointEvidence head_evidence;
    ViewpointEvidence pitch_evidence;
    std::chrono::steady_clock::time_point observed_at;
    std::uint64_t teleport_sequence = 0;
    bool head_stale = false;
    std::chrono::steady_clock::time_point received_at{};
};

struct TargetEntity {
    std::int32_t id = 0;
    std::uint64_t lifetime = 0;
    std::uint64_t world = 0;
    std::string type;

    std::optional<EntityPosition> position;
    std::optional<EntityPose> pose;
    std::optional<std::array<double, 2>> dimensions = {};
    std::string geometry = {};
    std::optional<double> scale = {};
    bool geometry_supported = false;
    bool reliable_lifetime = false;
};

struct EntityTargetSnapshot {
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world = 0;
    std::uint64_t world_sequence = 0;
    std::string dimension;
    std::optional<TargetEntity> player;
    PlayerOrientation orientation;
    std::vector<TargetEntity> entities;
    std::string reference_release = {};
};

struct PlayerLatency {
    std::int32_t milliseconds = 0;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    bool stale = false;
    std::chrono::steady_clock::time_point received_at{};
    bool operator==(const PlayerLatency&) const = default;
};

struct EntityRecord {
    std::int32_t id = 0;
    std::uint64_t generation = 0;
    std::uint64_t world = 0;
    EntityState state = EntityState::ReferenceOnly;

    std::optional<std::string> uuid;
    std::optional<std::string> name;
    std::optional<std::int32_t> type_id;
    std::string name_source;
    std::uint64_t name_sequence = 0;
    std::uint64_t first_sequence = 0;
    std::uint64_t last_sequence = 0;
    bool local_player = false;
    std::int32_t protocol = 0;
    std::optional<std::string> type_name;
    std::string type_source;
    std::uint64_t type_sequence = 0;

    std::optional<EntityPosition> position;
    std::string position_issue;

    std::map<std::string, EntityObservation> observations;
    std::map<std::string, std::uint64_t> observation_gaps;
    std::uint64_t omitted_observations = 0;

    std::optional<EntitySkin> skin;
    std::optional<EntityPose> pose;
    EntityRotation rotation{};
    std::optional<PlayerLatency> player_latency;
};

struct EntitySpatialObservation {
    std::int32_t id = 0;
    std::uint64_t lifetime = 0;
    bool local_player = false;
    std::optional<EntityPosition> position;
    bool reliable_lifetime = false;
    std::optional<std::string> type_name = {};
    bool tracking_ended = false;
};

struct EntityActivityObservation {
    std::int32_t id = 0;
    std::uint64_t lifetime = 0;
    std::uint64_t world = 0;
    std::string kind;
    std::optional<EntityPosition> position;
    std::string dimension;
    std::uint64_t world_sequence = 0;
    nlohmann::json action_details = nullptr;
};

struct EntitySpatialBatch {
    std::uint64_t world = 0;
    std::string dimension;
    std::vector<EntitySpatialObservation> changes;
    std::vector<EntityActivityObservation> activity;
    std::uint64_t world_sequence = 0;
};

struct EntityHistoryEntry {
    std::int32_t id = 0;
    std::uint64_t generation = 0;
    std::uint64_t world = 0;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    PacketDirection direction = PacketDirection::ServerToClient;
    std::int32_t packet_id = 0;
    std::string packet_name;
    std::string action;
    std::string detail;
    std::optional<std::string> uuid;
    std::optional<std::string> name;
    EntityState state = EntityState::ReferenceOnly;
    std::optional<std::string> type_name;
    std::optional<EntityPosition> position;
    std::string position_issue;
};

struct EntityTrackerLimits {
    std::size_t entities = 4096;
    std::size_t profiles = 2048;
    std::size_t history = 8192;
    std::size_t packet_bytes = 64 * 1024;
};

struct EntityTrackerStats {
    std::size_t entities = 0;
    std::size_t profiles = 0;
    std::size_t history = 0;

    std::uint64_t evicted_entities = 0;
    std::uint64_t evicted_profiles = 0;
    std::uint64_t evicted_history = 0;
    std::uint64_t skipped_packets = 0;
    std::uint64_t partial_references = 0;
};

struct EntitySnapshot {
    bool enabled = false;
    EntityTrackerStats stats;
    std::size_t matches = 0;
    std::vector<EntityRecord> entries;
    std::optional<EntityRecord> local_player;
    PlayerOrientation orientation{};
    std::string session = {};
    std::uint64_t protocol_generation = 0;
    std::uint64_t world_sequence = 0;
    std::string dimension = {};
};

struct EntityHistorySnapshot {
    bool enabled = false;
    EntityTrackerStats stats;
    std::size_t matching_lifetimes = 0;
    std::size_t matching_events = 0;
    std::vector<EntityRecord> lifetimes;
    std::vector<EntityHistoryEntry> entries;
};

std::string_view entity_state_name(EntityState state);

class EntityTracker {
public:
    explicit EntityTracker(EntityTrackerLimits limits = {});
    void set_local_profile(std::string name, const std::array<std::byte, 16>& uuid);

    void record(const PlayPacketEvent& event);
    std::shared_ptr<const EntitySpatialBatch> record_spatial(const PlayPacketEvent& event);
    void record_gap(std::uint64_t sequence, std::string_view reason);

    EntitySnapshot snapshot(std::string_view filter = {}, bool include_removed = false, std::size_t maximum_entries = 50, std::span<const std::string> named_uuids = {}) const;
    EntityHistorySnapshot history(std::int32_t id, std::uint64_t generation = 0) const;
    EntityTargetSnapshot targeting_snapshot(std::string_view release = {}) const;
    EntityViewpoint viewpoint_snapshot(std::int32_t id, std::uint64_t lifetime, std::string_view release = {}) const;

    const EntityPosition* player_position() {
        const auto* player = local_id ? find_current(*local_id) : nullptr;
        if (!player || !is_open(player->state) || !player->position || !player->position_issue.empty()) {
            return nullptr;
        }
        return &*player->position;
    }

    std::uint64_t world_boundary_sequence() const {
        return world_sequence;
    }

private:
    struct Profile {
        std::string name;
        std::uint64_t sequence = 0;
        std::optional<EntitySkin> skin;
        std::optional<PlayerLatency> latency;
    };

    static bool is_open(EntityState state) {
        return state == EntityState::Spawned || state == EntityState::ReferenceOnly;
    }

    EntityRecord* find_current(std::int32_t id);
    EntityRecord* create(std::int32_t id, const PlayPacketEvent& event);
    EntityRecord* reference(std::int32_t id, const PlayPacketEvent& event);
    void append(EntityRecord& entity, const PlayPacketEvent& event, std::string_view packet_name, std::string action, std::string detail);

    void record_partial_reference(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void record_references(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void record_interaction(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);

    void record_world_change(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void reset_world(const PlayPacketEvent& event, std::string_view packet_name);
    void record_spawn(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);

    void record_profiles(const PlayPacketEvent& event, const StructuredPacket& packet);
    void record_player_latency(const PlayPacketEvent& event, const StructuredPacket& packet);
    void record_profile_removals(const PlayPacketEvent& event, const StructuredPacket& packet);
    void apply_profile(EntityRecord& entity);
    Profile& retain_profile(const std::string& uuid);
    void remember_profile(const std::string& uuid, const std::string& name, const std::optional<EntitySkin>& skin, const PlayPacketEvent& event);
    void invalidate_skins();

    void record_position(EntityRecord& entity, const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void invalidate_position(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket* packet);

    void record_viewpoint(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void invalidate_viewpoint(std::string_view packet_name);
    void record_rotation(EntityRecord& entity, const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void invalidate_rotation(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket* packet);

    std::string record_observations(EntityRecord& entity, const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket& packet);
    void invalidate_observations(const PlayPacketEvent& event, std::string_view packet_name, const StructuredPacket* packet);
    void record_metadata_configuration(const PlayPacketEvent& event);

    EntityTrackerStats stats() const;

    EntitySpatialBatch* spatial = nullptr;
    std::string dimension;
    EntityTrackerLimits limits;
    EntityTrackerStats counters;
    std::map<std::uint64_t, EntityRecord> entities;
    std::map<std::int32_t, std::uint64_t> current;
    std::map<std::string, Profile> profiles;
    std::deque<std::string> profile_order;
    std::deque<EntityHistoryEntry> timeline;

    std::uint64_t next_generation = 1;
    std::uint64_t world = 0;
    std::uint64_t world_sequence = 0;

    std::optional<std::int32_t> local_id;
    std::optional<std::string> local_uuid;
    std::optional<std::string> local_name;

    PlayerOrientation orientation;
    std::string viewpoint_session;
    std::int32_t viewpoint_protocol = 0;
    std::uint64_t viewpoint_generation = 0;

    std::map<std::string, std::vector<std::string>> metadata_registries;
    bool metadata_configuration_finished = false;
};

}
