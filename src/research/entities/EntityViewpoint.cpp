// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/EntityGeometry.hpp"
#include "research/ObservedViewpoint.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace m1tmc {

namespace {

std::optional<double> angle(const PacketField* value, const std::vector<std::byte>& payload) {
    if (
        !value ||
        !value->encoding ||
        value->encoding->kind != "f32" ||
        value->length != 4 ||
        value->offset > payload.size() ||
        payload.size() - value->offset < 4
    ) {
        return {};
    }

    std::uint32_t bits = 0;

    for (std::size_t index = 0; index < 4; ++index) {
        bits = (bits << 8) | std::to_integer<unsigned int>(payload[value->offset + index]);
    }

    const double result = std::bit_cast<float>(bits);

    return std::isfinite(result) ? std::optional<double>{result} : std::nullopt;
}

ViewpointEvidence evidence(const PlayPacketEvent& event, std::string_view name) {
    return {event.sequence, event.timestamp_unix_us, event.original.identifier, event.original.context.direction, std::string(name)};
}

TargetEntity target_entity(const EntityRecord& entity, bool dimensions = false, std::string_view release = {}) {
    TargetEntity result{
        entity.id,
        entity.generation,
        entity.world,
        entity.type_name.value_or(""),
        entity.position_issue.empty() ? entity.position : std::nullopt,
        entity.pose
    };
    result.scale = observed_entity_scale(entity);
    result.reliable_lifetime = entity.state == EntityState::Spawned && !entity.observation_gaps.contains("lifetime");

    if (dimensions) {
        if (const auto geometry = observed_entity_geometry(entity, release)) {
            result.dimensions = std::array<double, 2>{geometry->width, geometry->height};
            result.geometry = geometry->evidence;
            result.geometry_supported = geometry->targetable && !entity.observation_gaps.contains("lifetime");
        }
    }

    return result;
}

}

EntityTargetSnapshot EntityTracker::targeting_snapshot(std::string_view release) const {
    EntityTargetSnapshot result;
    result.session = viewpoint_session;
    result.protocol = viewpoint_protocol;
    result.protocol_generation = viewpoint_generation;
    result.world = world;
    result.world_sequence = world_sequence;
    result.dimension = dimension;
    result.orientation = orientation;
    result.entities.reserve(current.size());
    result.reference_release = release;

    for (const auto& [id, lifetime] : current) {
        const auto& entity = entities.at(lifetime);

        if (entity.state != EntityState::Spawned || entity.world != world) {
            continue;
        }

        if (entity.local_player) {
            result.player = target_entity(entity, true, release);
        } else {
            result.entities.push_back(target_entity(entity, true, release));
        }
    }

    return result;
}

EntityViewpoint EntityTracker::viewpoint_snapshot(std::int32_t id, std::uint64_t lifetime) const {
    EntityViewpoint result;
    result.session = viewpoint_session;
    result.protocol = viewpoint_protocol;
    result.protocol_generation = viewpoint_generation;
    result.world_sequence = world_sequence;
    result.dimension = dimension;
    result.sequence = world_sequence;
    const auto selected = current.find(id);

    if (!lifetime || selected == current.end() || selected->second != lifetime) {
        result.sample.issue = "The exact POV entity lifetime is no longer tracked";

        return result;
    }

    const auto& entity = entities.at(lifetime);
    result.sequence = std::max(result.sequence, entity.last_sequence);

    if (
        entity.state != EntityState::Spawned ||
        entity.world != world ||
        entity.observation_gaps.contains("lifetime") ||
        !entity.position_issue.empty()
    ) {
        result.sample.issue = "The POV entity lifetime or position is unavailable";

        return result;
    }

    if (entity.local_player) {
        result.sequence = std::max(result.sequence, orientation.continuity.sequence);
        result.sample = observed_player_viewpoint(entity.protocol, target_entity(entity), orientation);
    } else {
        result.sample = observed_entity_viewpoint(entity);
    }

    return result;
}

void EntityTracker::invalidate_viewpoint(std::string_view name) {
    if (name == "attach_entity" && viewpoint_protocol > 47) {
        return;
    }

    if (name == "camera") {
        orientation.camera_elsewhere = true;
    }

    if (name == "set_passengers" || name == "attach_entity") {
        orientation.riding = true;
        orientation.riding_unknown = true;
    }

    if (
        name == "position" ||
        name == "position_look" ||
        name == "look" ||
        name == "flying" ||
        name == "teleport_confirm" ||
        name == "camera" ||
        name == "set_passengers" ||
        name == "attach_entity" ||
        name == "player_input" ||
        name == "entity_action"
    ) {
        orientation.issue = "Player viewpoint continuity lost after an unreadable observation";
        orientation.yaw.reset();
        orientation.pitch.reset();
        orientation.needs_position = true;
        orientation.needs_angles = true;
    }
}

void EntityTracker::record_viewpoint(const PlayPacketEvent& event, std::string_view name, const StructuredPacket& packet) {
    if (
        event.origin != PlayPacketOrigin::Received ||
        event.decode_error ||
        event.replay_of ||
        event.draft_id ||
        !supports_observed_viewpoints(event.original.context.protocol_version) ||
        !local_id
    ) {
        return;
    }

    const auto* player = find_current(*local_id);

    if (!player || !player->local_player || player->state != EntityState::Spawned) {
        return;
    }

    const bool client = event.original.context.direction == PacketDirection::ClientToServer;
    const auto* id = find_field_in_anonymous_groups(packet.fields, "entityId");

    if (
        !client &&
        name == "attach_entity" &&
        event.original.context.protocol_version <= 47 &&
        id &&
        id->integer == local_id
    ) {
        const auto* leash = find_field_in_anonymous_groups(packet.fields, "leash");
        const auto* vehicle = find_field_in_anonymous_groups(packet.fields, "vehicleId");

        if (
            leash &&
            leash->integer == 0 &&
            vehicle &&
            vehicle->integer &&
            *vehicle->integer >= -1
        ) {
            orientation.vehicle = *vehicle->integer == -1 ? std::nullopt : std::optional<std::int32_t>(static_cast<std::int32_t>(*vehicle->integer));
            orientation.riding_unknown = false;
            orientation.riding = orientation.vehicle.has_value();
        }
    }

    if (!client && name == "camera") {
        const auto* camera = find_field_in_anonymous_groups(packet.fields, "cameraId");
        orientation.camera_elsewhere = !camera || camera->integer != local_id;
    }

    if (
        !client &&
        name == "set_passengers" &&
        id &&
        id->integer
    ) {
        const auto* passengers = find_field_in_anonymous_groups(packet.fields, "passengers");

        if (passengers) {
            const bool present = std::any_of(passengers->children.begin(), passengers->children.end(), [&](const auto& item) { return item.name.starts_with('[') && item.integer == local_id; });

            if (present) {
                orientation.vehicle = static_cast<std::int32_t>(*id->integer);
                orientation.riding_unknown = false;
            } else if (orientation.vehicle == id->integer) {
                orientation.vehicle.reset();
                orientation.riding_unknown = false;
            }

            orientation.riding = orientation.riding_unknown || orientation.vehicle.has_value();
        }
    }

    if (client && name == "teleport_confirm") {
        const auto* teleport = find_field_in_anonymous_groups(packet.fields, "teleportId");

        if (teleport && teleport->integer == orientation.pending_teleport) {
            orientation.pending_teleport.reset();
        }

        return;
    }

    if (client && name == "player_input") {
        const auto* inputs = find_field_in_anonymous_groups(packet.fields, "inputs");
        const auto* shift = inputs ? find_field_in_anonymous_groups(inputs->children, "shift") : nullptr;

        if (shift && shift->integer) {
            const bool intent = *shift->integer != 0;
            orientation.pose_intent_changed = orientation.pose_intent_changed || intent != orientation.crouch_intent;
            orientation.crouch_intent = intent;
        }
    }

    if (
        client &&
        name == "entity_action" &&
        id &&
        id->integer == local_id
    ) {
        const auto* action = find_field_in_anonymous_groups(packet.fields, "actionId");

        if (action && action->encoding && action->integer) {
            const auto found = action->encoding->choices.find(std::to_string(*action->integer));

            if (found != action->encoding->choices.end() && (found->second == "start_sneaking" || found->second == "stop_sneaking")) {
                orientation.crouch_intent = found->second == "start_sneaking";
                orientation.pose_intent_changed = true;
            }
        }
    }

    const bool correction = !client && name == "position";
    const bool movement = client && (name == "position" || name == "position_look" || name == "look" || name == "flying");

    if (!correction && !movement) {
        return;
    }

    if (correction) {
        const auto* dismount = find_field_in_anonymous_groups(packet.fields, "dismountVehicle");

        if (
            event.original.context.protocol_version >= 755 &&
            event.original.context.protocol_version <= 761 &&
            dismount &&
            dismount->integer == 1
        ) {
            orientation.vehicle.reset();
            orientation.riding = false;
            orientation.riding_unknown = false;
        }

        orientation.correction_sequence = event.sequence;
        const auto* teleport = find_field_in_anonymous_groups(packet.fields, "teleportId");
        orientation.pending_teleport = teleport && teleport->integer ? std::optional<std::int32_t>(static_cast<std::int32_t>(*teleport->integer)) : std::nullopt;
        orientation.needs_position = true;
        orientation.needs_angles = true;
        orientation.issue = orientation.pending_teleport
            ? "Server position correction: waiting for teleport confirmation and fresh client position/look"
            : "Server position correction: waiting for fresh client position/look";
    }

    if (name == "look" || name == "position_look" || correction) {
        auto yaw = angle(find_field_in_anonymous_groups(packet.fields, "yaw"), event.original.payload);
        auto pitch = angle(find_field_in_anonymous_groups(packet.fields, "pitch"), event.original.payload);

        if (correction) {
            const auto* flags = find_field_in_anonymous_groups(packet.fields, "flags");

            if ((!flags || !flags->integer) && event.original.context.protocol_version > 5) {
                yaw.reset();
                pitch.reset();
            } else if (flags && flags->integer) {
                if (*flags->integer & 8) {
                    yaw = yaw && orientation.yaw ? std::optional<double>(*yaw + *orientation.yaw) : std::nullopt;
                }

                if (*flags->integer & 16) {
                    pitch = pitch && orientation.pitch ? std::optional<double>(*pitch + *orientation.pitch) : std::nullopt;
                }
            }
        }

        if (
            !yaw ||
            !pitch ||
            !std::isfinite(*yaw) ||
            !std::isfinite(*pitch) ||
            *pitch < -90 ||
            *pitch > 90
        ) {
            invalidate_viewpoint(name);
            return;
        }

        orientation.yaw = std::remainder(*yaw, 360.0);
        orientation.pitch = *pitch;
        orientation.angles = evidence(event, name);

        if (client && !orientation.pending_teleport) {
            orientation.needs_angles = false;
        }
    }

    if (player->position && player->position_issue.empty() && player->position->sequence == event.sequence) {
        orientation.position = evidence(event, name);

        if (client && !orientation.pending_teleport) {
            orientation.needs_position = false;
        }
    }

    if (movement) {
        orientation.continuity = evidence(event, name);
        orientation.observed_at = std::chrono::steady_clock::now();
        orientation.received_at = event.received_at;

        if (!orientation.pending_teleport && !orientation.needs_position && !orientation.needs_angles) {
            orientation.issue.clear();
        }
    }
}

void EntityTracker::record_rotation(EntityRecord& entity, const PlayPacketEvent& event, std::string_view name, const StructuredPacket& packet) {
    if (
        entity.local_player ||
        entity.state != EntityState::Spawned ||
        event.original.context.direction != PacketDirection::ServerToClient ||
        !supports_observed_viewpoints(entity.protocol)
    ) {
        return;
    }

    const bool head = name == "entity_head_rotation";
    const bool body =
        name == "spawn_entity" ||
        name == "spawn_entity_living" ||
        name == "named_entity_spawn" ||
        name == "entity_look" ||
        name == "entity_move_look" ||
        name == "entity_teleport" ||
        name == "sync_entity_position";

    if (
        event.origin != PlayPacketOrigin::Received ||
        event.decode_error ||
        event.replay_of ||
        event.draft_id
    ) {
        if (head || body || name == "rel_entity_move") {
            entity.rotation.pitch.reset();
        }

        return;
    }

    if (!head && !body) {
        return;
    }

    const auto read_angle = [&](std::string_view key) -> std::optional<double> {
        const auto* value = find_field_in_anonymous_groups(packet.fields, key);

        if (
            value &&
            value->encoding &&
            value->encoding->kind == "i8" &&
            value->integer
        ) {
            return static_cast<double>(*value->integer) * 360 / 256;
        }

        return angle(value, event.original.payload);
    };

    auto& rotation = entity.rotation;

    if (head) {
        rotation.head_yaw = read_angle("headYaw");
        rotation.head_evidence = evidence(event, name);
        rotation.head_stale = !rotation.head_yaw;
    } else {
        auto yaw = read_angle("yaw");
        auto pitch = read_angle("pitch");

        if (name == "entity_teleport") {
            if (entity.protocol >= 768) {
                const auto* flags = find_field_in_anonymous_groups(packet.fields, "flags");

                if (!flags || !flags->integer) {
                    yaw.reset();
                    pitch.reset();
                } else {
                    if (*flags->integer & 8) {
                        yaw = yaw && rotation.body_yaw ? std::optional<double>(*yaw + *rotation.body_yaw) : std::nullopt;
                    }

                    if (*flags->integer & 16) {
                        pitch = pitch && rotation.pitch ? std::optional<double>(*pitch + *rotation.pitch) : std::nullopt;
                    }
                }
            }

            rotation.teleport_sequence = event.sequence;
            rotation.head_stale = rotation.head_yaw.has_value();
        }

        rotation.body_yaw = yaw ? std::optional<double>(std::remainder(*yaw, 360.0)) : std::nullopt;
        rotation.pitch = pitch && std::abs(*pitch) <= 90 ? pitch : std::nullopt;
        rotation.body_evidence = evidence(event, name);
        rotation.pitch_evidence = evidence(event, name);

        if (name == "spawn_entity_living" && find_field_in_anonymous_groups(packet.fields, "headYaw")) {
            rotation.head_yaw = read_angle("headYaw");
            rotation.head_evidence = evidence(event, name);
            rotation.head_stale = !rotation.head_yaw;
        }

        if (name == "sync_entity_position") {
            rotation.teleport_sequence = event.sequence;
            rotation.head_stale = rotation.head_yaw.has_value();
        }
    }

    rotation.observed_at = std::chrono::steady_clock::now();
    rotation.received_at = event.received_at;
}

void EntityTracker::invalidate_rotation(const PlayPacketEvent& event, std::string_view name, const StructuredPacket* packet) {
    if (
        event.original.context.direction != PacketDirection::ServerToClient ||
        (name != "entity_look" &&
            name != "entity_move_look" &&
            name != "entity_head_rotation" &&
            name != "entity_teleport" &&
            name != "sync_entity_position")
    ) {
        return;
    }

    const auto* id = packet ? find_field_in_anonymous_groups(packet->fields, "entityId") : nullptr;

    for (auto& [lifetime, entity] : entities) {
        if (
            entity.state != EntityState::Spawned ||
            entity.local_player ||
            (id && id->integer && entity.id != *id->integer)
        ) {
            continue;
        }

        if (name == "entity_head_rotation") {
            entity.rotation.head_yaw.reset();
            entity.rotation.head_stale = true;
            entity.rotation.pitch.reset();
        } else {
            entity.rotation.body_yaw.reset();
            entity.rotation.pitch.reset();
        }
    }
}

}
