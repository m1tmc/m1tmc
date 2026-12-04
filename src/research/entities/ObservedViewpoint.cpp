// SPDX-License-Identifier: MPL-2.0

#include "research/ObservedViewpoint.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/EntityGeometry.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace m1tmc {

namespace {

bool valid_position(const std::optional<EntityPosition>& value) {
    return value &&
        std::isfinite(value->x) &&
        std::isfinite(value->y) &&
        std::isfinite(value->z) &&
        std::abs(value->x) <= 30000000 &&
        std::abs(value->z) <= 30000000 &&
        std::abs(value->y) <= 20000000;
}

void estimate_eye(int protocol, ObservedViewpoint& result, const std::optional<EntityPose>& pose, bool crouch_intent, bool intent_changed) {
    if (protocol <= 5 && crouch_intent) {
        result.issue = "Historical crouching eye origin is unavailable";

        return;
    }

    const double crouching_height = protocol <= 404 ? 1.54 : 1.27;
    result.eye_height = crouch_intent ? crouching_height : 1.62;
    result.eye_evidence = crouch_intent ? "Approximate crouching eye height from client intent; pose unconfirmed" : "Approximate standing eye height; player pose is unobserved";

    if (pose && !pose->stale && !intent_changed) {
        switch (pose->value) {
            case 0:
                result.eye_height = 1.62;
                result.eye_evidence = "Observed standing pose; estimated eye height 1.62";
                break;
            case 5:
                result.eye_height = crouching_height;
                result.eye_evidence = protocol <= 404 ? "Observed crouching pose; estimated eye height 1.54" : "Observed crouching pose; estimated eye height 1.27";
                break;
            case 1:
            case 3:
            case 4:
                result.eye_height = 0.4;
                result.eye_evidence = "Observed swimming/flying/spin pose; estimated eye height 0.4";
                break;
            default:
                result.issue = "Observed player pose has no supported eye-origin approximation";

                return;
        }
    } else if (pose) {
        result.eye_evidence += "; previous pose is stale or client pose intent changed";
    }

    result.eye_evidence += ". Camera mode and visual interpolation are not reconstructed.";
}

bool stale(std::chrono::steady_clock::time_point observed, std::chrono::steady_clock::time_point now) {
    return observed == std::chrono::steady_clock::time_point{} || now < observed || now - observed > std::chrono::seconds(5);
}

}

std::array<double, 3> player_look_direction(double yaw, double pitch) {
    const double horizontal = std::remainder(yaw, 360.0) * std::numbers::pi / 180;
    const double vertical = pitch * std::numbers::pi / 180;
    std::array<double, 3> result{-std::sin(horizontal) * std::cos(vertical), -std::sin(vertical), std::cos(horizontal) * std::cos(vertical)};

    for (auto& component : result) {
        if (std::abs(component) < 1e-12) {
            component = 0;
        }
    }

    return result;
}

ObservedViewpoint observed_player_viewpoint(std::int32_t protocol, const std::optional<TargetEntity>& player, const PlayerOrientation& orientation, std::chrono::steady_clock::time_point now) {
    if (now == std::chrono::steady_clock::time_point{}) {
        now = std::chrono::steady_clock::now();
    }

    ObservedViewpoint result;
    result.local = true;

    if (!supports_observed_viewpoints(protocol)) {
        result.issue = "Player viewpoint decoding is unavailable for this protocol";
    } else if (!player || !valid_position(player->position)) {
        result.issue = "No trustworthy local-player position is available";
    } else if (player->position->sequence != orientation.position.sequence) {
        result.issue = "Local-player position has no eligible viewpoint provenance";
    } else if (!orientation.issue.empty()) {
        result.issue = orientation.issue;
    } else if (
        !orientation.yaw ||
        !orientation.pitch ||
        !std::isfinite(*orientation.yaw) ||
        !std::isfinite(*orientation.pitch) ||
        std::abs(*orientation.pitch) > 90
    ) {
        result.issue = "Local-player orientation is unavailable";
    } else if (!orientation.continuity.sequence || stale(orientation.observed_at, now)) {
        result.issue = "Local-player movement/orientation observations are stale (over 5 seconds)";
    } else if (orientation.camera_elsewhere || orientation.riding) {
        result.issue = "Camera or mounted-player eye origin cannot be reliably reconstructed";
    }

    if (!result.issue.empty()) {
        return result;
    }

    estimate_eye(protocol, result, player->pose, orientation.crouch_intent, orientation.pose_intent_changed);

    if (!result.issue.empty()) {
        return result;
    }

    if (
        player->scale &&
        std::isfinite(*player->scale) &&
        *player->scale >= 0.0625 &&
        *player->scale <= 16
    ) {
        result.eye_height *= *player->scale;
        result.eye_evidence += " Observed scale attribute applied.";
    } else {
        result.eye_evidence += " Scale unobserved; reference scale used.";
    }

    result.entity = player->id;
    result.lifetime = player->lifetime;
    result.world = player->world;

    result.origin = {player->position->x, player->position->y + result.eye_height, player->position->z};
    result.yaw = *orientation.yaw;
    result.pitch = *orientation.pitch;
    result.direction = player_look_direction(result.yaw, result.pitch);

    result.position_evidence = orientation.position;
    result.angle_evidence = orientation.angles;
    result.pitch_evidence = orientation.angles;
    result.observed_at = orientation.observed_at;
    result.received_at = orientation.received_at;
    result.discontinuity = orientation.correction_sequence;

    result.description = "Local player with observed client position and look. Estimated eye origin. Server acceptance unconfirmed.";
    result.available = true;

    return result;
}

ObservedViewpoint observed_entity_viewpoint(const EntityRecord& entity, std::chrono::steady_clock::time_point now) {
    if (now == std::chrono::steady_clock::time_point{}) {
        now = std::chrono::steady_clock::now();
    }

    ObservedViewpoint result;
    result.entity = entity.id;
    result.lifetime = entity.generation;
    result.world = entity.world;
    const auto& rotation = entity.rotation;
    const bool head = rotation.head_yaw && !rotation.head_stale;
    const auto yaw = head ? rotation.head_yaw : rotation.body_yaw;

    if (!supports_observed_viewpoints(entity.protocol) || entity.local_player) {
        result.issue = "Remote viewpoint observation requires a supported protocol and a remote entity";
    } else if (
        entity.state != EntityState::Spawned ||
        entity.observation_gaps.contains("lifetime") ||
        !entity.position_issue.empty() ||
        !valid_position(entity.position)
    ) {
        result.issue = "Entity lifetime or position is unavailable; use position-only Follow when available";
    } else if (
        !yaw ||
        !rotation.pitch ||
        !std::isfinite(*yaw) ||
        !std::isfinite(*rotation.pitch) ||
        std::abs(*rotation.pitch) > 90
    ) {
        result.issue = "Entity yaw/pitch is incomplete; position-only Follow remains available";
    } else {
        result.observed_at = std::max(entity.position->observed_at, rotation.observed_at);
        result.received_at = entity.position->observed_at > rotation.observed_at ? entity.position->received_at : rotation.received_at;

        if (result.observed_at == std::chrono::steady_clock::time_point{} || now < result.observed_at) {
            result.issue = "Remote position/rotation observation time is unavailable";
        }
    }

    if (!result.issue.empty()) {
        return result;
    }

    if (entity.type_name == "player") {
        estimate_eye(entity.protocol, result, entity.pose, false, false);

        if (const auto scale = observed_entity_scale(entity)) {
            result.eye_height *= *scale;
            result.eye_evidence += " Observed scale attribute applied.";
        } else {
            result.eye_evidence += " Scale unobserved; reference scale used.";
        }

        result.eye_evidence += " Remote mounted offsets are unavailable.";
    } else {
        result.eye_evidence = "Observed entity base position; eye height, scale and mounted offsets unavailable. This is an approximate base-position POV.";
    }

    if (!result.issue.empty()) {
        return result;
    }

    result.origin = {entity.position->x, entity.position->y + result.eye_height, entity.position->z};
    result.yaw = *yaw;
    result.pitch = *rotation.pitch;
    result.body_yaw = rotation.body_yaw;
    result.head_yaw = rotation.head_yaw;
    result.head_stale = rotation.head_stale;
    result.direction = player_look_direction(result.yaw, result.pitch);

    result.position_evidence = {
        entity.position->sequence,
        entity.position->timestamp_unix_us,
        entity.position->packet_id,
        entity.position->direction,
        entity.position->packet_name
    };
    result.angle_evidence = head ? rotation.head_evidence : rotation.body_evidence;
    result.pitch_evidence = rotation.pitch_evidence;
    result.discontinuity = rotation.teleport_sequence;

    result.description = head ? "Remote reconstruction from observed head yaw and packet pitch. Held between updates." : "Remote body orientation from observed entity yaw and pitch. Head yaw unavailable or stale.";

    if (stale(result.observed_at, now)) {
        result.description += "; held / stale remote evidence, current perspective unconfirmed";
    }

    result.available = true;

    return result;
}

}
