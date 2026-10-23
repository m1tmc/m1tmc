#pragma once

#include "research/EntityTracker.hpp"
#include "research/WorldTracker.hpp"

namespace m1tmc {

struct ObservedViewpoint {
    bool available = false;
    bool local = false;
    std::int32_t entity = 0;
    std::uint64_t lifetime = 0;
    std::uint64_t world = 0;
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
    double yaw = 0;
    double pitch = 0;
    double eye_height = 0;
    std::optional<double> body_yaw;
    std::optional<double> head_yaw;
    bool head_stale = false;
    ViewpointEvidence position_evidence;
    ViewpointEvidence angle_evidence;
    ViewpointEvidence pitch_evidence;
    std::chrono::steady_clock::time_point observed_at;
    std::uint64_t discontinuity = 0;
    std::string description;
    std::string eye_evidence;
    std::string issue;
};

ObservedViewpoint observed_player_viewpoint(std::int32_t protocol, const std::optional<TargetEntity>& player, const PlayerOrientation& orientation,
    std::chrono::steady_clock::time_point now = {});
ObservedViewpoint observed_entity_viewpoint(const EntityRecord& entity, std::chrono::steady_clock::time_point now = {});

struct WorldTargetInput {
    std::shared_ptr<const WorldSnapshot> source;
    EntityTargetSnapshot observed;
};

struct WorldRayHit {
    double distance = 0;
    std::array<double, 3> point{};
    std::optional<WorldBlockPosition> block;
    std::optional<std::uint16_t> state;
    std::uint64_t chunk_lifetime = 0;
    std::optional<TargetEntity> entity;
    std::string geometry;
};

struct WorldTargetResult {
    std::shared_ptr<const WorldSnapshot> source;
    std::optional<TargetEntity> player;
    PlayerOrientation orientation;
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
    std::vector<WorldRayHit> intersections;
    std::optional<double> first_unknown;
    double maximum_distance = 0;
    double eye_height = 0;
    std::string eye_evidence;
    std::string message;
    bool selectable = false;
    bool cancelled = false;
    std::size_t cells = 0;
    std::size_t entities_tested = 0;
    std::size_t entities_unavailable = 0;
    std::uint64_t microseconds = 0;
};

std::array<double, 3> player_look_direction(double yaw, double pitch);
WorldTargetResult target_observed_world(const WorldTargetInput& input, double maximum_distance = 1024,
    std::stop_token stop = {}, std::chrono::steady_clock::time_point now = {});
std::string world_target_unavailable(const WorldTargetResult& result, const WorldTargetInput& current,
    std::chrono::steady_clock::time_point now = {});

}
