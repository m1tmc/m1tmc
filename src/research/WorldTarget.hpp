// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/ClientTarget.hpp"
#include "research/ObservedViewpoint.hpp"
#include "research/WorldTracker.hpp"

namespace m1tmc {

struct ClientCamera {
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
};

struct WorldTargetInput {
    std::shared_ptr<const WorldSnapshot> source;
    EntityTargetSnapshot observed;
    std::optional<ClientCamera> client_camera = {};
    bool entities_only = false;
    std::optional<ClientTarget> client_target = {};
    bool require_client_hit = false;
};

struct WorldRayHit {
    double distance = 0;
    std::array<double, 3> point{};
    std::optional<WorldBlockPosition> block;
    std::optional<std::uint16_t> state;
    std::uint64_t chunk_lifetime = 0;
    std::optional<TargetEntity> entity;
    std::string geometry;
    bool shape_verified = false;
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
    bool client_camera = false;
    bool client_confirmed = false;
    bool cancelled = false;

    std::size_t cells = 0;
    std::size_t entities_tested = 0;
    std::size_t entities_unavailable = 0;
    std::uint64_t microseconds = 0;
    std::string reference_release = {};
};

bool client_target_dimension_matches(const ClientTarget& target, const WorldSnapshot& source);
bool same_client_target_terrain(const WorldTargetResult& result, const WorldSnapshot& current);
WorldTargetResult target_observed_world(const WorldTargetInput& input, double maximum_distance = 1024, std::stop_token stop = {}, std::chrono::steady_clock::time_point now = {});
std::string world_target_unavailable(const WorldTargetResult& result, const WorldTargetInput& current, std::chrono::steady_clock::time_point now = {});

}
