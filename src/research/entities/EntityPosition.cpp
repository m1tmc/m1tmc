// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "research/entities/EntityPackets.hpp"

#include <bit>
#include <cmath>
#include <utility>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

using entity_packets::is_position_packet;
using entity_packets::nonnegative_integer;

optional<double> coordinate(const PacketField* field, const vector<byte>& payload, bool block_position) {
    if (!field || !field->encoding) {
        return {};
    }

    if (field->encoding->kind == "i32" && field->integer) {
        return static_cast<double>(*field->integer) / (block_position ? 1 : 32);
    }

    if (block_position && field->encoding->kind == "packed_i" && field->integer) {
        return static_cast<double>(*field->integer);
    }

    if (
        field->encoding->kind != "f64" ||
        field->length != 8 ||
        field->offset > payload.size() ||
        payload.size() - field->offset < 8
    ) {
        return {};
    }

    uint64_t bits = 0;

    for (size_t index = 0; index < 8; ++index) {
        bits = (bits << 8) | to_integer<unsigned int>(payload[field->offset + index]);
    }

    const auto value = std::bit_cast<double>(bits);

    return std::isfinite(value) ? optional<double>{value} : optional<double>{};
}

}

void EntityTracker::record_position(EntityRecord& entity, const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    const PacketField* stance_field = nullptr;
    optional<double> stance;

    if (
        entity.protocol <= 47 &&
        event.original.context.direction == PacketDirection::ClientToServer &&
        (packet_name == "position" || packet_name == "position_look")
    ) {
        const auto y = coordinate(find_field_in_anonymous_groups(packet.fields, "y"), event.original.payload, false);
        stance_field = find_field_in_anonymous_groups(packet.fields, "stance");
        stance = coordinate(stance_field, event.original.payload, false);

        if (entity.protocol <= 5 && !stance) {
            entity.position_issue = "Client stance is unavailable or non-finite";
            return;
        }

        if (y == -999 && (entity.protocol == 47 || stance == -999)) {
            orientation.riding = true;
            orientation.riding_unknown = !orientation.vehicle;
            entity.position_issue = "Mounted movement contains steering data, not a world position";
            return;
        }
    }

    const bool delta = packet_name == "rel_entity_move" || packet_name == "entity_move_look";
    unsigned int flags = 0;

    if (
        !delta &&
        event.original.context.direction == PacketDirection::ServerToClient &&
        (packet_name == "position" || packet_name == "entity_teleport")
    ) {
        const auto field = find_field_in_anonymous_groups(packet.fields, "flags");

        if (field && field->integer) {
            flags = static_cast<unsigned int>(*field->integer) & 7;
        }
    }

    const bool relative = delta || flags != 0;

    if (relative && !entity.position) {
        entity.position_issue = "Relative update has no trustworthy absolute baseline";
        return;
    }

    if (relative && !entity.position_issue.empty()) {
        return;
    }

    EntityPosition position;
    const auto* location = packet_name == "spawn_entity_painting" ? find_field_in_anonymous_groups(packet.fields, "location") : nullptr;
    vector<const vector<PacketField>*> updates{location ? &location->children : &packet.fields};
    const PacketField* steps = nullptr;

    if (entity.protocol == 777 && delta) {
        const auto* movement = find_field_in_anonymous_groups(packet.fields, "move");
        const auto* linear = movement ? find_field_in_anonymous_groups(movement->children, "linear") : nullptr;
        steps = movement ? find_field_in_anonymous_groups(movement->children, "steps") : nullptr;
        updates.clear();

        if (linear) {
            updates.push_back(&linear->children);
        }
    } else if (entity.protocol == 777 && packet_name == "sync_entity_position") {
        steps = find_field_in_anonymous_groups(packet.fields, "steps");
    }

    if (steps) {
        updates.clear();

        for (const auto& step : steps->children) {
            if (step.name.starts_with('[')) {
                updates.push_back(&step.children);
            }
        }
    }

    if (updates.empty()) {
        entity.position_issue = "Position path has no observed endpoint";
        return;
    }

    const string_view fields[]{delta ? "dX" : "x", delta ? "dY" : "y", delta ? "dZ" : "z"};
    double* coordinates[]{&position.x, &position.y, &position.z};
    double previous[]{
        entity.position ? entity.position->x : 0,
        entity.position ? entity.position->y : 0,
        entity.position ? entity.position->z : 0
    };

    for (const auto* update : updates) {
        for (size_t index = 0; index < 3; ++index) {
            const auto field = find_field_in_anonymous_groups(*update, fields[index]);

            if (delta) {
                if (
                    !field ||
                    !field->integer ||
                    !field->encoding ||
                    (field->encoding->kind != "i8" && field->encoding->kind != "i16")
                ) {
                    entity.position_issue = "Unsupported relative position encoding";
                    return;
                }

                const double scale = field->encoding->kind == "i8" ? 32 : 4096;

                if (entity.protocol <= 340) {
                    *coordinates[index] = (std::floor(previous[index] * scale) + static_cast<double>(*field->integer)) / scale;
                } else {
                    *coordinates[index] = *field->integer == 0 ? previous[index] : (std::floor(previous[index] * scale + 0.5) + static_cast<double>(*field->integer)) / scale;
                }
            } else {
                const auto value = coordinate(field, event.original.payload, location != nullptr);

                if (!value) {
                    entity.position_issue = "Position fields unavailable or non-finite";
                    return;
                }

                *coordinates[index] = *value + ((flags & (1U << index)) ? previous[index] : 0);

                if (
                    index == 1 &&
                    entity.protocol <= 5 &&
                    packet_name == "position" &&
                    event.original.context.direction == PacketDirection::ServerToClient
                ) {
                    *coordinates[index] -= static_cast<double>(1.62f);
                }
            }

            if (!std::isfinite(*coordinates[index])) {
                entity.position_issue = "Position calculation is non-finite";
                return;
            }

            previous[index] = *coordinates[index];
        }
    }

    position.observed_at = std::chrono::steady_clock::now();
    position.received_at = event.received_at;
    position.timestamp_unix_us = event.timestamp_unix_us;
    position.packet_id = event.original.identifier;
    position.sequence = event.sequence;
    position.anchor_sequence = relative ? entity.position->anchor_sequence : event.sequence;
    position.elapsed_us = event.elapsed_us;
    position.direction = event.original.context.direction;
    position.packet_name = packet_name;
    position.relative = relative;
    entity.position = move(position);
    entity.position_issue.clear();

    if (
        entity.protocol <= 5 &&
        stance &&
        (entity.observations.size() < MAXIMUM_ENTITY_OBSERVATIONS || entity.observations.contains("Stance Y"))
    ) {
        entity.observations["Stance Y"] = {stance_field->value, string(packet_name), event.sequence, event.elapsed_us, false, {}};
    }
}

void EntityTracker::invalidate_position(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket* packet) {
    if (
        !is_position_packet(packet_name) &&
        packet_name != "login" &&
        packet_name != "respawn" &&
        packet_name != "entity_destroy" &&
        packet_name != "destroy_entity"
    ) {
        return;
    }

    if (packet_name == "login" || packet_name == "respawn") {
        record_gap(event.sequence, "World identity update could not be decoded");
        return;
    }

    optional<int32_t> id;

    if (packet_name == "position" || packet_name == "position_look") {
        id = local_id;

        if (!id) {
            return;
        }
    } else if (packet) {
        const auto field = find_field_in_anonymous_groups(packet->fields, "entityId");

        if (field && field->offset <= packet->consumed && field->length <= packet->consumed - field->offset) {
            id = nonnegative_integer(field);
        }
    }

    for (auto& [generation, entity] : entities) {
        if (is_open(entity.state) && (!id || entity.id == *id)) {
            entity.position_issue = "Position or lifetime update skipped @ sequence " + to_string(event.sequence);

            if (spatial) {
                spatial->changes.push_back({entity.id, entity.generation, entity.local_player, {}});
                spatial->activity.push_back({entity.id, entity.generation, entity.world, "tracking_gap", {}, dimension, world_sequence});
            }
        }
    }
}

}
