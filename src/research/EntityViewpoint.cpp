#include "research/EntityTracker.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace m1tmc {

namespace {

const PacketField* field(const std::vector<PacketField>& fields, std::string_view name) {
    for (const auto& value : fields) {
        if (value.name == name) {
            return &value;
        }
        if (value.name == "anonymous") {
            if (const auto* nested = field(value.children, name)) {
                return nested;
            }
        }
    }
    return nullptr;
}

std::optional<double> angle(const PacketField* value, const std::vector<std::byte>& payload) {
    if (!value || !value->encoding || value->encoding->kind != "f32" || value->length != 4
        || value->offset > payload.size() || payload.size() - value->offset < 4) {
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

TargetEntity target_entity(const EntityRecord& entity) {
    return {entity.id, entity.generation, entity.world, entity.type_name.value_or(""),
        entity.position_issue.empty() ? entity.position : std::nullopt, entity.pose};
}

}

void EntityTracker::invalidate_viewpoint(std::string_view name) {
    if (name == "camera") {
        orientation.camera_elsewhere = true;
    }
    if (name == "set_passengers") {
        orientation.riding = true;
        orientation.riding_unknown = true;
    }
    if (name == "position" || name == "position_look" || name == "look" || name == "flying" || name == "teleport_confirm"
        || name == "camera" || name == "set_passengers" || name == "player_input" || name == "entity_action") {
        orientation.issue = "Player viewpoint continuity lost after an unreadable observation";
        orientation.yaw.reset();
        orientation.pitch.reset();
        orientation.needs_position = true;
        orientation.needs_angles = true;
    }
}

void EntityTracker::record_viewpoint(const PlayPacketEvent& event, std::string_view name, const StructuredPacket& packet) {
    if (event.origin != PlayPacketOrigin::Received || event.decode_error || event.replay_of || event.draft_id
        || event.original.context.protocol_version < 769 || event.original.context.protocol_version > 772 || !local_id) {
        return;
    }
    const auto* player = find_current(*local_id);
    if (!player || !player->local_player || player->state != EntityState::Spawned) {
        return;
    }
    const bool client = event.original.context.direction == PacketDirection::ClientToServer;
    const auto* id = field(packet.fields, "entityId");
    if (!client && name == "camera") {
        const auto* camera = field(packet.fields, "cameraId");
        orientation.camera_elsewhere = !camera || camera->integer != local_id;
    }
    if (!client && name == "set_passengers" && id && id->integer) {
        const auto* passengers = field(packet.fields, "passengers");
        if (passengers) {
            const bool present = std::any_of(passengers->children.begin(), passengers->children.end(), [&](const auto& item) {
                return item.name.starts_with('[') && item.integer == local_id;
            });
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
        const auto* teleport = field(packet.fields, "teleportId");
        if (teleport && teleport->integer == orientation.pending_teleport) {
            orientation.pending_teleport.reset();
        }
        return;
    }
    if (client && name == "player_input") {
        const auto* inputs = field(packet.fields, "inputs");
        const auto* shift = inputs ? field(inputs->children, "shift") : nullptr;
        if (shift && shift->integer) {
            const bool intent = *shift->integer != 0;
            orientation.pose_intent_changed = orientation.pose_intent_changed || intent != orientation.crouch_intent;
            orientation.crouch_intent = intent;
        }
    }
    if (client && name == "entity_action" && id && id->integer == local_id) {
        const auto* action = field(packet.fields, "actionId");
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
        const auto* teleport = field(packet.fields, "teleportId");
        orientation.pending_teleport = teleport && teleport->integer ? std::optional<std::int32_t>(static_cast<std::int32_t>(*teleport->integer)) : std::nullopt;
        orientation.needs_position = true;
        orientation.needs_angles = true;
        orientation.issue = "Server position correction: waiting for teleport confirmation and fresh client position/look";
    }
    if (name == "look" || name == "position_look" || correction) {
        auto yaw = angle(field(packet.fields, "yaw"), event.original.payload);
        auto pitch = angle(field(packet.fields, "pitch"), event.original.payload);
        if (correction) {
            const auto* flags = field(packet.fields, "flags");
            if (!flags || !flags->integer) {
                yaw.reset();
                pitch.reset();
            } else {
                if (*flags->integer & 8) {
                    yaw = yaw && orientation.yaw ? std::optional<double>(*yaw + *orientation.yaw) : std::nullopt;
                }
                if (*flags->integer & 16) {
                    pitch = pitch && orientation.pitch ? std::optional<double>(*pitch + *orientation.pitch) : std::nullopt;
                }
            }
        }
        if (!yaw || !pitch || !std::isfinite(*yaw) || !std::isfinite(*pitch) || *pitch < -90 || *pitch > 90) {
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
        if (!orientation.pending_teleport && !orientation.needs_position && !orientation.needs_angles) {
            orientation.issue.clear();
        }
    }
}

EntityTargetSnapshot EntityTracker::targeting_snapshot() const {
    EntityTargetSnapshot result;
    result.session = viewpoint_session;
    result.protocol = viewpoint_protocol;
    result.protocol_generation = viewpoint_generation;
    result.world = world;
    result.world_sequence = world_sequence;
    result.dimension = dimension;
    result.orientation = orientation;
    result.entities.reserve(current.size());
    for (const auto& [id, lifetime] : current) {
        const auto& entity = entities.at(lifetime);
        if (entity.state != EntityState::Spawned || entity.world != world) {
            continue;
        }
        if (entity.local_player) {
            result.player = target_entity(entity);
        } else {
            result.entities.push_back(target_entity(entity));
        }
    }
    return result;
}

}
