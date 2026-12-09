// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/EntityTracker.hpp"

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
    std::chrono::steady_clock::time_point received_at{};
};

struct EntityViewpoint {
    std::string session;
    std::int32_t protocol = 0;
    std::uint64_t protocol_generation = 0;
    std::uint64_t world_sequence = 0;
    std::string dimension;
    std::uint64_t sequence = 0;
    std::uint64_t loss_epoch = 0;
    ObservedViewpoint sample;
};

std::array<double, 3> player_look_direction(double yaw, double pitch);
ObservedViewpoint observed_player_viewpoint(std::int32_t protocol, const std::optional<TargetEntity>& player, const PlayerOrientation& orientation, std::chrono::steady_clock::time_point now = {});
ObservedViewpoint observed_entity_viewpoint(const EntityRecord& entity, std::chrono::steady_clock::time_point now = {});
ObservedViewpoint observed_entity_pov(const EntityRecord& entity, const PlayerOrientation& orientation, std::string_view release);

}
