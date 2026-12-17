// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "research/entities/EntityPackets.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace m1tmc {

using std::int32_t;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

bool entity_packets::is_relevant_packet(string_view name, PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return name == "use_entity" ||
            name == "attack" ||
            name == "entity_action" ||
            name == "query_entity_nbt" ||
            name == "pick_item_from_entity" ||
            name == "position" ||
            name == "position_look" ||
            name == "look" ||
            name == "flying" ||
            name == "player_input" ||
            name == "teleport_confirm";
    }

    static constexpr string_view names[]{
        "spawn_entity",
        "named_entity_spawn",
        "spawn_entity_living",
        "spawn_entity_painting",
        "spawn_entity_experience_orb",
        "player_info",
        "player_remove",
        "entity_destroy",
        "destroy_entity",
        "login",
        "respawn",
        "position",
        "update_health",
        "entity_status",
        "sync_entity_position",
        "rel_entity_move",
        "entity_move_look",
        "entity_look",
        "remove_entity_effect",
        "entity_head_rotation",
        "camera",
        "entity_metadata",
        "attach_entity",
        "entity_velocity",
        "entity_equipment",
        "set_passengers",
        "entity_sound_effect",
        "collect",
        "entity_teleport",
        "update_attributes",
        "entity_update_attributes",
        "entity_effect",
        "damage_event",
        "hurt_animation"
    };
    return std::ranges::find(names, name) != std::end(names);
}

namespace {

using entity_packets::is_relevant_packet;
using entity_packets::is_position_packet;
using entity_packets::nonnegative_integer;
using entity_packets::is_spawn_packet;
using entity_packets::summarize_packet;

constexpr StructuredDecodeLimits ENTITY_PACKET_LIMITS{.nodes = 8192, .depth = 32, .entries = 1024};

bool is_lifecycle_packet(string_view name) {
    return is_spawn_packet(name) ||
        name == "player_info" ||
        name == "player_remove" ||
        name == "entity_destroy" ||
        name == "destroy_entity" ||
        name == "login" ||
        name == "respawn";
}

void add_target(vector<int32_t>& targets, const PacketField* field) {
    const auto id = nonnegative_integer(field);

    if (id && std::ranges::find(targets, *id) == targets.end()) {
        targets.push_back(*id);
    }
}

void add_array_targets(vector<int32_t>& targets, const PacketField* field) {
    if (!field) {
        return;
    }

    for (const PacketField& item : field->children) {
        if (item.name.starts_with('[')) {
            add_target(targets, &item);
        }
    }
}

vector<int32_t> entity_targets(string_view name, const StructuredPacket& packet) {
    vector<int32_t> targets;

    if (name == "entity_destroy") {
        add_array_targets(targets, find_field_in_anonymous_groups(packet.fields, "entityIds"));

        return targets;
    }

    if (name == "collect") {
        add_target(targets, find_field_in_anonymous_groups(packet.fields, "collectedEntityId"));
        add_target(targets, find_field_in_anonymous_groups(packet.fields, "collectorEntityId"));

        return targets;
    }

    string_view primary_field = "entityId";

    if (name == "use_entity") {
        primary_field = "target";
    } else if (name == "camera") {
        primary_field = "cameraId";
    }

    add_target(targets, find_field_in_anonymous_groups(packet.fields, primary_field));

    if (name == "attach_entity") {
        add_target(targets, find_field_in_anonymous_groups(packet.fields, "vehicleId"));
    } else if (name == "set_passengers") {
        add_array_targets(targets, find_field_in_anonymous_groups(packet.fields, "passengers"));
    }

    return targets;
}

}

string_view entity_state_name(EntityState state) {
    switch (state) {
        case EntityState::ReferenceOnly:
            return "reference_only";
        case EntityState::Spawned:
            return "spawned";
        case EntityState::Removed:
            return "removed";
        case EntityState::Superseded:
            return "superseded";
        case EntityState::WorldReset:
            return "world_reset";
        case EntityState::EvidenceGap:
            return "evidence_gap";
    }

    return "unknown";
}

EntityTracker::EntityTracker(EntityTrackerLimits limits) : limits(limits) {
}

void EntityTracker::record(const PlayPacketEvent& event) {
    const auto& packet = event.original;

    if (packet.context.state == ProtocolState::Configuration) {
        record_metadata_configuration(event);
        return;
    }

    if (
        event.injected ||
        event.delivery ||
        event.interception ||
        packet.context.state != ProtocolState::Play
    ) {
        return;
    }

    const auto name = get_play_packet_name(packet.identifier, packet.context);

    if (
        name == "start_configuration" &&
        packet.context.direction == PacketDirection::ServerToClient &&
        event.origin == PlayPacketOrigin::Received &&
        !event.replay_of &&
        !event.draft_id
    ) {
        record_gap(event.sequence, "Minecraft configuration restarted");
        return;
    }

    if (!name || !is_relevant_packet(*name, packet.context.direction)) {
        return;
    }

    const auto packet_name = *name;
    optional<StructuredPacket> decoded;

    if (limits.entities != 0 && packet.payload.size() <= limits.packet_bytes) {
        decoded = decode_packet_structure({packet.identifier, packet.payload}, packet.context, ENTITY_PACKET_LIMITS);
    }

    if (!decoded || decoded->status != StructuredDecodeStatus::Complete || decoded->consumed != packet.payload.size()) {
        ++counters.skipped_packets;

        if (packet_name == "player_info") {
            invalidate_skins();
        }

        const auto* evidence = decoded ? &*decoded : nullptr;
        invalidate_position(event, packet_name, evidence);
        invalidate_viewpoint(packet_name);
        invalidate_rotation(event, packet_name, evidence);
        invalidate_observations(event, packet_name, evidence);

        if (decoded) {
            record_partial_reference(event, packet_name, *decoded);
        }

        return;
    }

    if (
        event.origin == PlayPacketOrigin::Received &&
        !event.decode_error &&
        !event.replay_of &&
        !event.draft_id
    ) {
        const auto generation = event.protocol_generation.value_or(0);

        if (
            metadata_configuration_finished &&
            viewpoint_session == event.session_id &&
            viewpoint_protocol == packet.context.protocol_version
        ) {
            if (generation == viewpoint_generation || (viewpoint_generation < std::numeric_limits<uint64_t>::max() && generation == viewpoint_generation + 1)) {
                viewpoint_generation = generation;
            }

            metadata_configuration_finished = false;
        }

        if (
            (!viewpoint_session.empty() && viewpoint_session != event.session_id) ||
            (viewpoint_generation && viewpoint_generation != generation) ||
            (viewpoint_protocol && viewpoint_protocol != packet.context.protocol_version)
        ) {
            record_gap(event.sequence, "Connection or protocol generation changed");
        }

        viewpoint_session = event.session_id;
        viewpoint_protocol = packet.context.protocol_version;
        viewpoint_generation = generation;
    }

    const bool local_position = packet_name == "position" || (packet_name == "position_look" && packet.context.direction == PacketDirection::ClientToServer);

    if (packet_name == "update_health" || local_position) {
        EntityRecord* entity = local_id ? find_current(*local_id) : nullptr;

        if (entity && is_open(entity->state)) {
            if (local_position) {
                const bool first = !entity->position || !entity->position_issue.empty();
                record_position(*entity, event, packet_name, *decoded);
                append(*entity, event, packet_name, first ? "first_position" : "position", summarize_packet(*decoded));
            } else {
                append(*entity, event, packet_name, "vitals", record_observations(*entity, event, packet_name, *decoded));
            }
        }
    } else if (packet_name == "player_info") {
        record_profiles(event, *decoded);
        record_player_latency(event, *decoded);
    } else if (packet_name == "player_remove") {
        record_profile_removals(event, *decoded);
    } else if (packet_name == "login" || packet_name == "respawn") {
        record_world_change(event, packet_name, *decoded);
    } else if (is_spawn_packet(packet_name)) {
        record_spawn(event, packet_name, *decoded);
    } else {
        record_references(event, packet_name, *decoded);
    }

    record_viewpoint(event, packet_name, *decoded);
}

std::shared_ptr<const EntitySpatialBatch> EntityTracker::record_spatial(const PlayPacketEvent& event) {
    EntitySpatialBatch batch;
    const auto previous_world = world;
    spatial = &batch;
    record(event);
    spatial = nullptr;

    if (batch.changes.empty() && batch.activity.empty() && previous_world == world) {
        return {};
    }

    batch.world = world;
    batch.dimension = dimension;
    batch.world_sequence = world_sequence;

    return std::make_shared<const EntitySpatialBatch>(std::move(batch));
}

void EntityTracker::record_gap(uint64_t sequence, string_view reason) {
    orientation = {};
    ++counters.skipped_packets;

    for (auto& [generation, entity] : entities) {
        if (!is_open(entity.state)) {
            continue;
        }

        entity.state = EntityState::EvidenceGap;

        if (spatial) {
            spatial->activity.push_back({entity.id, entity.generation, entity.world, "tracking_gap", {}, dimension, world_sequence});
        }

        entity.position_issue = "Capture evidence gap before #" + to_string(sequence) + ": " + string(reason.substr(0, 160));
        entity.observation_gaps["capture"] = sequence;

        if (entity.player_latency) {
            entity.player_latency->stale = true;
        }

        for (auto& [name, observation] : entity.observations) {
            observation.stale = true;
        }

        if (entity.skin) {
            entity.skin->stale = true;
        }
    }

    current.clear();
    metadata_registries.clear();
    metadata_configuration_finished = false;
    dimension.clear();
    world_sequence = 0;
    profiles.clear();
    profile_order.clear();
    local_id.reset();
    local_uuid.reset();
    local_name.reset();
    ++world;
}

EntityRecord* EntityTracker::find_current(int32_t id) {
    const auto found = current.find(id);

    if (found == current.end()) {
        return nullptr;
    }

    return &entities.at(found->second);
}

EntityRecord* EntityTracker::create(int32_t id, const PlayPacketEvent& event) {
    if (limits.entities == 0) {
        return nullptr;
    }

    while (entities.size() >= limits.entities) {
        const auto oldest = entities.begin();
        const auto selected = current.find(oldest->second.id);

        if (selected != current.end() && selected->second == oldest->first) {
            current.erase(selected);
        }

        if (spatial) {
            spatial->changes.push_back({oldest->second.id, oldest->second.generation, oldest->second.local_player, {}, false, oldest->second.type_name, true});

            if (is_open(oldest->second.state)) {
                spatial->activity.push_back({
                    oldest->second.id,
                    oldest->second.generation,
                    oldest->second.world,
                    "tracking_evicted",
                    {},
                    dimension,
                    world_sequence
                });
            }
        }

        entities.erase(oldest);
        ++counters.evicted_entities;
    }

    if (world == 0) {
        world = 1;
    }

    EntityRecord record;
    record.id = id;
    record.generation = next_generation++;
    record.world = world;
    record.first_sequence = event.sequence;
    record.last_sequence = event.sequence;
    record.protocol = event.original.context.protocol_version;
    current[id] = record.generation;

    return &entities.emplace(record.generation, std::move(record)).first->second;
}

EntityRecord* EntityTracker::reference(int32_t id, const PlayPacketEvent& event) {
    EntityRecord* existing = find_current(id);

    if (existing && is_open(existing->state)) {
        return existing;
    }

    return create(id, event);
}

void EntityTracker::append(EntityRecord& entity, const PlayPacketEvent& event, string_view packet_name, string action, string detail) {
    entity.last_sequence = event.sequence;

    if (spatial) {
        const bool position_event = action == "position" || action == "first_position";
        const bool lifecycle_event =
            action == "spawn" ||
            action == "remove" ||
            action == "superseded" ||
            action == "world_reset";
        const bool valid_position = entity.position && entity.position_issue.empty();
        const bool new_position = valid_position && entity.position->sequence == event.sequence;

        if (lifecycle_event || (position_event && new_position)) {
            auto kind = action == "position" && packet_name == "entity_teleport" ? "teleport" : action;
            spatial->activity.push_back({
                entity.id,
                entity.generation,
                entity.world,
                std::move(kind),
                valid_position ? entity.position : std::nullopt,
                dimension,
                world_sequence
            });
        }

        const bool open = is_open(entity.state);

        if (!open || !entity.position_issue.empty() || new_position) {
            spatial->changes.push_back({
                entity.id,
                entity.generation,
                entity.local_player,
                open && valid_position ? entity.position : std::nullopt,
                entity.state == EntityState::Spawned,
                entity.type_name,
                !open
            });
        }
    }

    if (limits.history == 0) {
        return;
    }

    EntityHistoryEntry entry;
    entry.id = entity.id;
    entry.generation = entity.generation;
    entry.world = entity.world;
    entry.sequence = event.sequence;
    entry.elapsed_us = event.elapsed_us;
    entry.direction = event.original.context.direction;
    entry.packet_id = event.original.identifier;
    entry.packet_name = packet_name;
    entry.action = std::move(action);
    entry.detail = std::move(detail);
    entry.uuid = entity.uuid;
    entry.name = entity.name;
    entry.state = entity.state;
    entry.type_name = entity.type_name;
    entry.position = entity.position;
    entry.position_issue = entity.position_issue;

    if (timeline.size() < limits.history) {
        timeline.push_back(std::move(entry));
    } else {
        const auto oldest = counters.evicted_history % timeline.size();
        timeline[oldest] = std::move(entry);
        ++counters.evicted_history;
    }
}

void EntityTracker::record_partial_reference(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (is_lifecycle_packet(packet_name) || packet.status != StructuredDecodeStatus::Partial) {
        return;
    }

    const PacketField* prefix = find_field_in_anonymous_groups(packet.fields, "entityId");
    const auto id = nonnegative_integer(prefix);

    if (!id || !prefix->encoding || prefix->length == 0) {
        return;
    }

    if (prefix->offset > packet.consumed || prefix->length > packet.consumed - prefix->offset) {
        return;
    }

    EntityRecord* entity = reference(*id, event);

    if (entity) {
        ++counters.partial_references;
        append(*entity, event, packet_name, "partial_reference", "Validated entity-ID prefix; body undecoded: " + packet.message);
    }
}

void EntityTracker::record_references(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (packet_name == "use_entity" || packet_name == "attack") {
        record_interaction(event, packet_name, packet);
    }

    const bool removed = packet_name == "entity_destroy" || packet_name == "destroy_entity";
    const bool position_packet = is_position_packet(packet_name);
    const bool transform = position_packet || packet_name == "entity_look";
    const auto targets = entity_targets(packet_name, packet);
    const auto detail = transform || targets.empty() ? string{} : summarize_packet(packet);

    for (const int32_t id : targets) {
        EntityRecord* entity = removed ? find_current(id) : reference(id, event);

        if (removed && !entity) {
            entity = create(id, event);
        }

        if (!entity) {
            continue;
        }

        string_view action = "reference";

        if (removed) {
            entity->state = EntityState::Removed;
            action = "remove";
        }

        if (position_packet) {
            const bool first = !entity->position || !entity->position_issue.empty();
            record_position(*entity, event, packet_name, packet);
            action = first ? "first_position" : "position";
        }

        record_rotation(*entity, event, packet_name, packet);
        auto summary = record_observations(*entity, event, packet_name, packet);

        if (transform) {
            summary = summarize_packet(packet, summary);
        } else if (summary.empty()) {
            summary = detail;
        }

        append(*entity, event, packet_name, string(action), std::move(summary));
    }
}

void EntityTracker::record_interaction(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    const auto protocol = event.original.context.protocol_version;

    if (
        !spatial ||
        !supports_observed_world(protocol) ||
        event.origin != PlayPacketOrigin::Received ||
        event.decode_error ||
        event.replay_of ||
        event.draft_id ||
        event.original.context.direction != PacketDirection::ClientToServer
    ) {
        return;
    }

    const bool attack = packet_name == "attack";
    const auto id = nonnegative_integer(find_field_in_anonymous_groups(packet.fields, attack ? "entityId" : "target"));
    const auto* mouse = find_field_in_anonymous_groups(packet.fields, "mouse");
    const auto* location = find_field_in_anonymous_groups(packet.fields, "location");

    if (!id || (mouse && (!mouse->integer || *mouse->integer < 0 || *mouse->integer > 2))) {
        return;
    }

    nlohmann::json details;
    if (attack) {
        details["action"] = "attack";
    } else if (mouse) {
        const string actions[]{"interact", "attack", "interact_at"};
        details["action"] = actions[*mouse->integer];
    } else if (location && location->vector_value) {
        details["action"] = "interact";
        details["hitLocation"] = *location->vector_value;
    } else {
        return;
    }

    if (const auto* sneaking = find_field_in_anonymous_groups(packet.fields, "sneaking")) {
        if (!sneaking->integer || (*sneaking->integer != 0 && *sneaking->integer != 1)) {
            return;
        }

        details["sneaking"] = *sneaking->integer != 0;
    }

    if (const auto* hand = find_field_in_anonymous_groups(packet.fields, "hand"); hand && hand->length) {
        if (!hand->integer || (*hand->integer != 0 && *hand->integer != 1)) {
            return;
        }

        details["hand"] = *hand->integer;
    }

    if (mouse && *mouse->integer == 2) {
        details["hitLocation"] = nlohmann::json::array();

        for (const auto* name : {"x", "y", "z"}) {
            const auto* value = find_field_in_anonymous_groups(packet.fields, name);

            if (!value || !value->encoding || value->encoding->kind != "f32") {
                return;
            }

            const auto number = nlohmann::json::parse(value->value, nullptr, false);

            if (!number.is_number() || !std::isfinite(number.get<double>())) {
                return;
            }

            details["hitLocation"].push_back(number);
        }
    }

    EntityActivityObservation observed;
    observed.id = *id;
    observed.world = world;
    observed.world_sequence = world_sequence;
    observed.dimension = dimension;
    observed.kind = "entity_interaction";
    const auto* entity = find_current(*id);
    const bool resolved =
        entity &&
        entity->state == EntityState::Spawned &&
        entity->world == world &&
        world_sequence &&
        !dimension.empty();
    details["resolved"] = resolved;

    if (resolved) {
        observed.lifetime = entity->generation;
        observed.position = entity->position_issue.empty() ? entity->position : std::nullopt;

        if (entity->type_name) {
            details["entityType"] = *entity->type_name;
        }

        if (entity->name) {
            details["entityName"] = *entity->name;
        }
    } else {
        details["resolution"] = "Target has no reliably observed spawned lifetime in this world";
    }

    observed.action_details = std::move(details);
    spatial->activity.push_back(std::move(observed));
}

}
