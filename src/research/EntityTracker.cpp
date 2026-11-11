// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "protocol/ProtocolVersion.hpp"

#include "protocol/EntityType.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::int32_t;
using std::move;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_PROFILE_NAME_BYTES = 64;
constexpr size_t MAXIMUM_ENTITY_SUMMARY_CHARACTERS = 384;
constexpr size_t MAXIMUM_HISTORY_LIFETIMES = 20;
constexpr size_t MAXIMUM_HISTORY_EVENTS = 40;
constexpr StructuredDecodeLimits ENTITY_PACKET_LIMITS{.nodes = 8192, .depth = 32, .entries = 1024};

enum class EntitySearch { Any, Id, Name, Type, Uuid };

bool is_open(EntityState state) {
    return state == EntityState::Spawned || state == EntityState::ReferenceOnly;
}

const PacketField* find_field(const vector<PacketField>& fields, string_view name) {
    for (const PacketField& field : fields) {
        if (field.name == name) {
            return &field;
        }
        if (field.name == "anonymous") {
            const auto member = find_field(field.children, name);
            if (member) {
                return member;
            }
        }
    }
    return nullptr;
}

optional<int32_t> entity_identifier(const PacketField* field) {
    if (!field || !field->integer) {
        return {};
    }
    const auto value = *field->integer;
    if (value < 0 || value > std::numeric_limits<int32_t>::max()) {
        return {};
    }
    return static_cast<int32_t>(value);
}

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
    if (field->encoding->kind != "f64" || field->length != 8 || field->offset > payload.size() || payload.size() - field->offset < 8) {
        return {};
    }
    uint64_t bits = 0;
    for (size_t index = 0; index < 8; ++index) {
        bits = (bits << 8) | to_integer<unsigned int>(payload[field->offset + index]);
    }
    const auto value = std::bit_cast<double>(bits);
    return std::isfinite(value) ? optional<double>{value} : optional<double>{};
}

optional<string> read_profile_name(const PacketField* field, const vector<byte>& payload, size_t maximum = MAXIMUM_PROFILE_NAME_BYTES) {
    if (!field || !field->encoding || field->encoding->kind != "string") {
        return {};
    }
    if (field->offset > payload.size() || field->length > payload.size() - field->offset) {
        return {};
    }
    size_t length = 0;
    for (size_t prefix = 0; prefix < std::min(field->length, size_t{5}); ++prefix) {
        const auto part = to_integer<unsigned int>(payload[field->offset + prefix]);
        length |= static_cast<size_t>(part & 0x7f) << (prefix * 7);
        if (part & 0x80) {
            continue;
        }
        if (length == 0 || length > maximum || length != field->length - prefix - 1) {
            return {};
        }
        string result;
        for (size_t index = 0; index < length; ++index) {
            result += static_cast<char>(payload[field->offset + prefix + 1 + index]);
        }
        return result;
    }
    return {};
}

optional<EntitySkin> read_skin(const vector<PacketField>& fields, const vector<byte>& payload, uint64_t sequence) {
    const auto* properties = find_field(fields, "properties");
    if (!properties) {
        properties = find_field(fields, "data");
    }
    if (!properties) {
        return {};
    }
    optional<EntitySkin> result;
    for (const auto& property : properties->children) {
        if (!property.name.starts_with('[') || read_profile_name(find_field(property.children, "name"), payload) != "textures") {
            continue;
        }
        if (result) {
            return EntitySkin{{}, sequence, false, "Duplicate texture properties"};
        }
        const auto value = read_profile_name(find_field(property.children, "value"), payload, MAXIMUM_ENTITY_TEXTURE_BYTES);
        result = EntitySkin{value.value_or(""), sequence, false, value ? "" : "Texture property unavailable or exceeds 4096 bytes"};
    }
    return result;
}

string summarize_packet(const StructuredPacket& packet, string_view observations = {}) {
    string result;
    for (const PacketField& field : packet.fields) {
        if (!field.children.empty() || field.value == "no bytes") {
            continue;
        }
        if (!result.empty()) {
            result += ", ";
        }
        result += field.name + "=" + field.value;
        if (result.size() > MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
            result.resize(MAXIMUM_ENTITY_SUMMARY_CHARACTERS);
            result += "...";
            break;
        }
    }
    if (!observations.empty() && result.size() < MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
        result += (result.empty() ? "" : "; ") + string(observations);
        if (result.size() > MAXIMUM_ENTITY_SUMMARY_CHARACTERS) {
            result.resize(MAXIMUM_ENTITY_SUMMARY_CHARACTERS);
            result += "...";
        }
    }
    return result;
}

string ascii_lowercase(string_view value) {
    string result(value);
    for (char& character : result) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
    return result;
}

optional<string> entity_uuid(const PacketField* field, const vector<byte>& payload) {
    if (!field || !field->encoding) {
        return {};
    }
    if (field->encoding->kind == "UUID" && field->length == 16) {
        return field->value;
    }
    const auto text = read_profile_name(field, payload);
    if (!text || (text->size() != 32 && text->size() != 36)) {
        return {};
    }
    string result;
    size_t index = 0;
    for (size_t digit = 0; digit < 32; ++digit) {
        if (digit == 8 || digit == 12 || digit == 16 || digit == 20) {
            result += '-';
            if (text->size() == 36 && (*text)[index++] != '-') {
                return {};
            }
        }
        char character = (*text)[index++];
        if (character >= 'A' && character <= 'F') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
        if ((character < '0' || character > '9') && (character < 'a' || character > 'f')) {
            return {};
        }
        result += character;
    }
    return result;
}

bool is_spawn_packet(string_view name) {
    return name == "spawn_entity" || name == "named_entity_spawn" || name == "spawn_entity_living" || name == "spawn_entity_painting" ||
        name == "spawn_entity_experience_orb";
}

bool is_position_packet(string_view name) {
    return name == "position" || name == "position_look" || name == "rel_entity_move" || name == "entity_move_look" || name == "entity_teleport" ||
        name == "sync_entity_position" || is_spawn_packet(name);
}

bool is_relevant_packet(string_view name, PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return name == "use_entity" || name == "entity_action" || name == "query_entity_nbt" || name == "pick_item_from_entity" || name == "position" ||
            name == "position_look" || name == "look" || name == "flying" || name == "player_input" || name == "teleport_confirm";
    }
    static constexpr string_view names[]{"spawn_entity", "named_entity_spawn", "spawn_entity_living", "spawn_entity_painting", "spawn_entity_experience_orb",
        "player_info", "player_remove", "entity_destroy", "destroy_entity", "login", "respawn", "position", "update_health", "entity_status",
        "sync_entity_position", "rel_entity_move", "entity_move_look", "entity_look", "remove_entity_effect", "entity_head_rotation", "camera",
        "entity_metadata", "attach_entity", "entity_velocity", "entity_equipment", "set_passengers", "entity_sound_effect", "collect", "entity_teleport", "update_attributes",
        "entity_update_attributes", "entity_effect", "damage_event", "hurt_animation"};
    return std::ranges::find(names, name) != std::end(names);
}

bool is_lifecycle_packet(string_view name) {
    return is_spawn_packet(name) || name == "player_info" || name == "player_remove" || name == "entity_destroy" || name == "destroy_entity" ||
        name == "login" || name == "respawn";
}

void add_target(vector<int32_t>& targets, const PacketField* field) {
    const auto id = entity_identifier(field);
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
        add_array_targets(targets, find_field(packet.fields, "entityIds"));
        return targets;
    }
    if (name == "collect") {
        add_target(targets, find_field(packet.fields, "collectedEntityId"));
        add_target(targets, find_field(packet.fields, "collectorEntityId"));
        return targets;
    }
    string_view primary_field = "entityId";
    if (name == "use_entity") {
        primary_field = "target";
    } else if (name == "camera") {
        primary_field = "cameraId";
    }
    add_target(targets, find_field(packet.fields, primary_field));
    if (name == "attach_entity") {
        add_target(targets, find_field(packet.fields, "vehicleId"));
    } else if (name == "set_passengers") {
        add_array_targets(targets, find_field(packet.fields, "passengers"));
    }
    return targets;
}

bool matches_entity(const EntityRecord& entity, EntitySearch search, string_view query, int32_t requested_id) {
    switch (search) {
        case EntitySearch::Id:
            return entity.id == requested_id;
        case EntitySearch::Name:
            return entity.name && ascii_lowercase(*entity.name).find(query) != string::npos;
        case EntitySearch::Type:
            return entity.type_name && ascii_lowercase(*entity.type_name).find(query) != string::npos;
        case EntitySearch::Uuid:
            return entity.uuid && entity.uuid->find(query) != string::npos;
        case EntitySearch::Any:
            return query.empty() || ascii_lowercase(entity.name.value_or("")).find(query) != string::npos ||
                entity.uuid.value_or("").find(query) != string::npos || ascii_lowercase(entity.type_name.value_or("")).find(query) != string::npos;
    }
    return false;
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

void EntityTracker::set_local_profile(string name, const std::array<byte, 16>& uuid) {
    if (name.empty() || name.size() > MAXIMUM_PROFILE_NAME_BYTES) {
        return;
    }
    ostringstream output;
    for (size_t index = 0; index < uuid.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) {
            output << '-';
        }
        output << std::hex << std::setfill('0') << std::setw(2) << to_integer<unsigned int>(uuid[index]);
    }
    local_uuid = output.str();
    local_name = move(name);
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
            spatial->changes.push_back({oldest->second.id, oldest->second.generation, oldest->second.local_player, {}});
            if (is_open(oldest->second.state)) {
                spatial->activity.push_back(
                    {oldest->second.id, oldest->second.generation, oldest->second.world, "tracking_evicted", {}, dimension, world_sequence});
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
    return &entities.emplace(record.generation, move(record)).first->second;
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
    if (spatial &&
        (action == "spawn" || action == "remove" || action == "superseded" || action == "world_reset" || action == "position" || action == "first_position")) {
        auto kind = action;
        if (action == "position" && packet_name == "entity_teleport") {
            kind = "teleport";
        }
        const bool valid = entity.position && entity.position_issue.empty();
        if ((action != "position" && action != "first_position") || (valid && entity.position->sequence == event.sequence)) {
            spatial->activity.push_back(
                {entity.id, entity.generation, entity.world, move(kind), valid ? entity.position : std::nullopt, dimension, world_sequence});
        }
    }
    if (spatial && ((!is_open(entity.state) || !entity.position_issue.empty()) || (entity.position && entity.position->sequence == event.sequence))) {
        spatial->changes.push_back(
            {entity.id, entity.generation, entity.local_player, is_open(entity.state) && entity.position_issue.empty() ? entity.position : std::nullopt, entity.state == EntityState::Spawned});
    }
    if (limits.history == 0) {
        return;
    }
    if (timeline.size() == limits.history) {
        timeline.pop_front();
        ++counters.evicted_history;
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
    entry.action = move(action);
    entry.detail = move(detail);
    entry.uuid = entity.uuid;
    entry.name = entity.name;
    entry.state = entity.state;
    entry.type_name = entity.type_name;
    entry.position = entity.position;
    entry.position_issue = entity.position_issue;
    timeline.push_back(move(entry));
}

void EntityTracker::apply_profile(EntityRecord& entity) {
    if (!entity.uuid) {
        return;
    }
    const auto found = profiles.find(*entity.uuid);
    if (found != profiles.end()) {
        if (!found->second.name.empty()) {
            entity.name = found->second.name;
            entity.name_source = "player_info";
            entity.name_sequence = found->second.sequence;
        }
        entity.player_latency = found->second.latency;
        entity.skin = found->second.skin;
    }
    if (!entity.name && entity.local_player && local_uuid == entity.uuid && local_name) {
        entity.name = local_name;
        entity.name_source = "client_login";
        entity.name_sequence = 0;
    }
}

void EntityTracker::remember_profile(const string& uuid, const string& name, const optional<EntitySkin>& skin, const PlayPacketEvent& event) {
    if (limits.profiles > 0) {
        if (!profiles.contains(uuid)) {
            while (profiles.size() >= limits.profiles) {
                profiles.erase(profile_order.front());
                profile_order.pop_front();
                ++counters.evicted_profiles;
            }
            profile_order.push_back(uuid);
        }
        const auto previous = profiles.find(uuid);
        const auto latency = previous == profiles.end() ? optional<PlayerLatency>{} : previous->second.latency;
        profiles[uuid] = {name, event.sequence, skin, latency};
    }
    for (auto& [generation, entity] : entities) {
        if (!is_open(entity.state) || entity.uuid != uuid) {
            continue;
        }
        entity.name = name;
        entity.name_source = "player_info";
        entity.name_sequence = event.sequence;
        entity.skin = skin;
        append(entity, event, "player_info", "profile", "UUID matched profile name");
    }
}

void EntityTracker::invalidate_skins() {
    for (auto& [uuid, profile] : profiles) {
        if (profile.latency) {
            profile.latency->stale = true;
        }
        if (profile.skin) {
            profile.skin->stale = true;
        }
    }
    for (auto& [generation, entity] : entities) {
        if (is_open(entity.state) && entity.player_latency) {
            entity.player_latency->stale = true;
        }
        if (is_open(entity.state) && entity.skin) {
            entity.skin->stale = true;
        }
        if (is_open(entity.state)) {
            if (const auto entry = entity.observations.find("Player list (name match)"); entry != entity.observations.end()) {
                entry->second.stale = true;
            }
        }
    }
}

void EntityTracker::reset_world(const PlayPacketEvent& event, string_view packet_name) {
    orientation = {};
    for (auto& [generation, entity] : entities) {
        if (!is_open(entity.state)) {
            continue;
        }
        entity.state = EntityState::WorldReset;
        append(entity, event, packet_name, "world_reset", "World lifecycle boundary; previous entity mapping closed");
    }
    current.clear();
    ++world;
}

void EntityTracker::record_partial_reference(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (is_lifecycle_packet(packet_name) || packet.status != StructuredDecodeStatus::Partial) {
        return;
    }
    const PacketField* prefix = find_field(packet.fields, "entityId");
    const auto id = entity_identifier(prefix);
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

void EntityTracker::record_profiles(const PlayPacketEvent& event, const StructuredPacket& packet) {
    if (event.original.context.protocol_version <= 5) {
        const auto name = read_profile_name(find_field(packet.fields, "playerName"), event.original.payload);
        const auto* online = find_field(packet.fields, "online");
        const auto* ping = find_field(packet.fields, "ping");
        if (!name || !online || !online->integer || !ping || !ping->integer) {
            return;
        }
        for (const auto& [id, lifetime] : current) {
            auto& entity = entities.at(lifetime);
            if (entity.state != EntityState::Spawned || entity.type_name != "player" || entity.name != name) {
                continue;
            }
            const string key = "Player list (name match)";
            if (entity.observations.contains(key) || entity.observations.size() < MAXIMUM_ENTITY_OBSERVATIONS) {
                entity.observations[key] = {string(*online->integer ? "online" : "offline") + "; ping " + to_string(*ping->integer) + " ms",
                    "player_info", event.sequence, event.elapsed_us, false, {}};
                append(entity, event, "player_info", "profile", "Name-only player-list evidence; no UUID association");
            }
        }
        return;
    }
    const PacketField* action = find_field(packet.fields, "action");
    if (!action) {
        return;
    }
    string action_name;
    if (action->integer && action->encoding) {
        const auto label = action->encoding->choices.find(to_string(*action->integer));
        if (label != action->encoding->choices.end()) {
            action_name = label->second;
        }
    }
    if (action_name == "remove_player") {
        record_profile_removals(event, packet);
        return;
    }
    const PacketField* add_player = find_field(action->children, "add_player");
    const bool adding = action_name == "add_player" || (add_player && add_player->integer && *add_player->integer != 0);
    if (!adding) {
        return;
    }
    const PacketField* data = find_field(packet.fields, "data");
    if (!data) {
        ++counters.skipped_packets;
        invalidate_skins();
        return;
    }
    vector<std::pair<string, Profile>> updates;
    for (const PacketField& item : data->children) {
        if (!item.name.starts_with('[')) {
            continue;
        }
        const PacketField* uuid = find_field(item.children, "uuid");
        const PacketField* profile = find_field(item.children, "player");
        const auto name = read_profile_name(find_field(profile ? profile->children : item.children, "name"), event.original.payload);
        if (!uuid || uuid->length != 16 || !name) {
            ++counters.skipped_packets;
            invalidate_skins();
            return;
        }
        updates.emplace_back(
            uuid->value, Profile{*name, event.sequence, read_skin(profile ? profile->children : item.children, event.original.payload, event.sequence), {}});
    }
    for (const auto& [uuid, profile] : updates) {
        remember_profile(uuid, profile.name, profile.skin, event);
    }
}

void EntityTracker::record_player_latency(const PlayPacketEvent& event, const StructuredPacket& packet) {
    if (event.origin != PlayPacketOrigin::Received || event.decode_error || event.replay_of || event.draft_id) {
        return;
    }
    const auto* action = find_field(packet.fields, "action");
    if (!action) {
        return;
    }
    bool latency_update = false;
    if (const auto* flag = find_field(action->children, "update_latency")) {
        latency_update = flag->integer && *flag->integer != 0;
    } else if (action->integer && action->encoding) {
        const auto choice = action->encoding->choices.find(to_string(*action->integer));
        latency_update = choice != action->encoding->choices.end() && (choice->second == "update_latency" || choice->second == "add_player");
    }
    const auto* data = find_field(packet.fields, "data");
    if (!latency_update || !data) {
        return;
    }
    vector<std::pair<string, PlayerLatency>> updates;
    for (const auto& item : data->children) {
        if (!item.name.starts_with('[')) {
            continue;
        }
        const auto uuid = entity_uuid(find_field(item.children, "uuid"), event.original.payload);
        const auto* latency = find_field(item.children, "latency");
        if (!latency) {
            latency = find_field(item.children, "ping");
        }
        if (!uuid || !latency || !latency->integer || *latency->integer < 0 || *latency->integer > std::numeric_limits<int32_t>::max()) {
            invalidate_skins();
            ++counters.skipped_packets;
            return;
        }
        updates.push_back({*uuid, {static_cast<int32_t>(*latency->integer), event.sequence, event.elapsed_us, false, event.received_at}});
    }
    for (const auto& [uuid, latency] : updates) {
        if (limits.profiles) {
            if (!profiles.contains(uuid)) {
                while (profiles.size() >= limits.profiles) {
                    profiles.erase(profile_order.front());
                    profile_order.pop_front();
                    ++counters.evicted_profiles;
                }
                profile_order.push_back(uuid);
            }
            profiles[uuid].latency = latency;
        }
        for (auto& [generation, entity] : entities) {
            if (is_open(entity.state) && entity.uuid == uuid) {
                entity.player_latency = latency;
                append(entity, event, "player_info", "latency", "Server-reported player latency " + to_string(latency.milliseconds) + " ms");
            }
        }
    }
}

void EntityTracker::record_profile_removals(const PlayPacketEvent& event, const StructuredPacket& packet) {
    const PacketField* players = find_field(packet.fields, "players");
    if (!players) {
        players = find_field(packet.fields, "data");
    }
    if (!players) {
        ++counters.skipped_packets;
        return;
    }
    for (const PacketField& player : players->children) {
        if (!player.name.starts_with('[')) {
            continue;
        }
        const auto field = player.encoding ? &player : find_field(player.children, "uuid");
        const auto uuid = entity_uuid(field, event.original.payload);
        if (!uuid) {
            ++counters.skipped_packets;
            return;
        }
        if (const auto profile = profiles.find(*uuid); profile != profiles.end()) {
            profile->second.latency.reset();
        }
        for (auto& [generation, entity] : entities) {
            if (is_open(entity.state) && entity.uuid == uuid) {
                if (entity.player_latency) {
                    entity.player_latency->stale = true;
                }
                const auto name = get_play_packet_name(event.original.identifier, event.original.context).value_or("player_remove");
                append(entity, event, name, "profile_removed", "Profile removed; no entity despawn observed");
            }
        }
    }
}

void EntityTracker::record_world_change(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    auto id = local_id;
    if (packet_name == "login") {
        id = entity_identifier(find_field(packet.fields, "entityId"));
        if (!id) {
            ++counters.skipped_packets;
            return;
        }
    }
    reset_world(event, packet_name);
    world_sequence = event.sequence;
    const auto* world_state = find_field(packet.fields, "worldState");
    const auto* world_name = world_state ? find_field(world_state->children, "name") : nullptr;
    if (!world_name && event.original.context.protocol_version >= 735 && event.original.context.protocol_version <= 765) {
        world_name = find_field(packet.fields, "worldName");
    }
    dimension = read_profile_name(world_name, event.original.payload, 512).value_or("");
    const auto* definition = get_protocol_definition(event.original.context.protocol_version);
    if (event.original.context.protocol_version <= 578 && definition && definition->chunks &&
        definition->chunks->numeric_dimension) {
        const auto* numeric = find_field(packet.fields, "dimension");
        if (numeric && numeric->integer && *numeric->integer >= -1 && *numeric->integer <= 1) {
            dimension = "Dimension " + to_string(*numeric->integer);
        }
    }
    if (!id) {
        return;
    }
    local_id = id;
    EntityRecord* entity = create(*id, event);
    if (!entity) {
        return;
    }
    entity->state = EntityState::Spawned;
    entity->local_player = true;
    entity->uuid = local_uuid;
    entity->type_name = "player";
    entity->type_source = packet_name;
    entity->type_sequence = event.sequence;
    apply_profile(*entity);
    append(*entity, event, packet_name, "local_player", summarize_packet(packet));
}

void EntityTracker::record_spawn(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    const auto id = entity_identifier(find_field(packet.fields, "entityId"));
    const auto* type_field = find_field(packet.fields, "type");
    auto type = entity_identifier(type_field);
    if (event.original.context.protocol_version <= 47 && packet_name == "spawn_entity" && type_field && type_field->integer &&
        type_field->encoding && type_field->encoding->kind == "i8") {
        type = static_cast<int32_t>(*type_field->integer);
    }
    const PacketField* uuid = find_field(packet.fields, "objectUUID");
    if (!uuid) {
        uuid = find_field(packet.fields, "playerUUID");
    }
    if (!uuid) {
        uuid = find_field(packet.fields, "entityUUID");
    }
    const auto identity = entity_uuid(uuid, event.original.payload);
    const bool legacy_identity = event.original.context.protocol_version <= 5 && uuid && read_profile_name(uuid, event.original.payload, 64).has_value();
    const auto name_field = find_field(packet.fields, "playerName");
    const auto name = read_profile_name(name_field, event.original.payload);
    const bool needs_type = packet_name == "spawn_entity" || packet_name == "spawn_entity_living";
    if (!id || (needs_type && !type) || (uuid && !identity && !legacy_identity) || (name_field && !name)) {
        ++counters.skipped_packets;
        return;
    }
    EntityRecord* entity = find_current(*id);
    if (entity && is_open(entity->state)) {
        entity->state = EntityState::Superseded;
        append(*entity, event, packet_name, "superseded", "Spawn establishes a new lifetime for this entity ID");
    }
    entity = create(*id, event);
    if (!entity) {
        return;
    }
    entity->state = EntityState::Spawned;
    entity->uuid = identity;
    entity->type_id = type;
    if (type) {
        const auto* data = find_field(packet.fields, "objectData");
        const auto object_data = data && data->integer ? optional<int32_t>{static_cast<int32_t>(*data->integer)} : std::nullopt;
        const auto type_name = get_entity_type_name(entity->protocol, *type, packet_name == "spawn_entity", object_data);
        if (type_name) {
            entity->type_name = *type_name;
        }
    } else if (packet_name == "named_entity_spawn") {
        entity->type_name = "player";
    } else if (packet_name == "spawn_entity_painting") {
        entity->type_name = "painting";
    } else if (packet_name == "spawn_entity_experience_orb") {
        entity->type_name = "experience_orb";
    }
    entity->type_source = packet_name;
    entity->type_sequence = event.sequence;
    apply_profile(*entity);
    if (name) {
        entity->name = name;
        entity->name_source = packet_name;
        entity->name_sequence = event.sequence;
    }
    record_position(*entity, event, packet_name, packet);
    record_rotation(*entity, event, packet_name, packet);
    const auto observations = record_observations(*entity, event, packet_name, packet);
    if (legacy_identity) {
        if (entity->observations.size() < MAXIMUM_ENTITY_OBSERVATIONS) {
            entity->observations["Legacy player ID"] = {*read_profile_name(uuid, event.original.payload, 64), string(packet_name), event.sequence, event.elapsed_us, false, {}};
        } else {
            ++entity->omitted_observations;
        }
        entity->skin = read_skin(packet.fields, event.original.payload, event.sequence);
    }
    append(*entity, event, packet_name, "spawn", summarize_packet(packet, observations));
}

void EntityTracker::record_references(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (packet_name == "use_entity") {
        record_interaction(event, packet);
    }
    const bool removed = packet_name == "entity_destroy" || packet_name == "destroy_entity";
    const auto targets = entity_targets(packet_name, packet);
    const auto detail = summarize_packet(packet);
    for (const int32_t id : targets) {
        EntityRecord* entity = removed ? find_current(id) : reference(id, event);
        if (!entity) {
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
        if (is_position_packet(packet_name)) {
            const bool first = !entity->position || !entity->position_issue.empty();
            record_position(*entity, event, packet_name, packet);
            action = first ? "first_position" : "position";
        }
        record_rotation(*entity, event, packet_name, packet);
        const auto observations = record_observations(*entity, event, packet_name, packet);
        const bool transform = is_position_packet(packet_name) || packet_name == "entity_look";
        auto summary = observations.empty() ? detail : observations;
        if (transform) {
            summary = summarize_packet(packet, observations);
        }
        append(*entity, event, packet_name, string(action), move(summary));
    }
}

void EntityTracker::record_interaction(const PlayPacketEvent& event, const StructuredPacket& packet) {
    const auto protocol = event.original.context.protocol_version;
    if (!spatial || !supports_observed_world(protocol) || event.origin != PlayPacketOrigin::Received || event.decode_error || event.replay_of || event.draft_id ||
        event.original.context.direction != PacketDirection::ClientToServer) {
        return;
    }
    const auto id = entity_identifier(find_field(packet.fields, "target"));
    const auto* mouse = find_field(packet.fields, "mouse");
    const auto* sneaking = find_field(packet.fields, "sneaking");
    if (!id || !mouse || !mouse->integer || *mouse->integer < 0 || *mouse->integer > 2 || !sneaking || !sneaking->integer ||
        (*sneaking->integer != 0 && *sneaking->integer != 1)) {
        return;
    }
    const string actions[]{"interact", "attack", "interact_at"};
    nlohmann::json details{{"action", actions[*mouse->integer]}, {"sneaking", *sneaking->integer != 0}};
    if (*mouse->integer != 1) {
        const auto* hand = find_field(packet.fields, "hand");
        if (!hand || !hand->integer || (*hand->integer != 0 && *hand->integer != 1)) {
            return;
        }
        details["hand"] = *hand->integer;
    }
    if (*mouse->integer == 2) {
        details["hitLocation"] = nlohmann::json::array();
        for (const auto* name : {"x", "y", "z"}) {
            const auto* value = find_field(packet.fields, name);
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
    const bool resolved = entity && entity->state == EntityState::Spawned && entity->world == world && world_sequence && !dimension.empty();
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
    observed.action_details = move(details);
    spatial->activity.push_back(move(observed));
}

void EntityTracker::record_position(EntityRecord& entity, const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (entity.protocol <= 47 && event.original.context.direction == PacketDirection::ClientToServer &&
        (packet_name == "position" || packet_name == "position_look")) {
        const auto y = coordinate(find_field(packet.fields, "y"), event.original.payload, false);
        const auto stance = coordinate(find_field(packet.fields, "stance"), event.original.payload, false);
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
    if (!delta && event.original.context.direction == PacketDirection::ServerToClient && (packet_name == "position" || packet_name == "entity_teleport")) {
        const auto field = find_field(packet.fields, "flags");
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
    const auto* location = packet_name == "spawn_entity_painting" ? find_field(packet.fields, "location") : nullptr;
    vector<const vector<PacketField>*> updates{location ? &location->children : &packet.fields};
    const PacketField* steps = nullptr;
    if (entity.protocol == 777 && delta) {
        const auto* movement = find_field(packet.fields, "move");
        const auto* linear = movement ? find_field(movement->children, "linear") : nullptr;
        steps = movement ? find_field(movement->children, "steps") : nullptr;
        updates.clear();
        if (linear) {
            updates.push_back(&linear->children);
        }
    } else if (entity.protocol == 777 && packet_name == "sync_entity_position") {
        steps = find_field(packet.fields, "steps");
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
    double previous[]{entity.position ? entity.position->x : 0, entity.position ? entity.position->y : 0, entity.position ? entity.position->z : 0};
    for (const auto* update : updates) {
        for (size_t index = 0; index < 3; ++index) {
            const auto field = find_field(*update, fields[index]);
            if (delta) {
                if (!field || !field->integer || !field->encoding || (field->encoding->kind != "i8" && field->encoding->kind != "i16")) {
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
                if (index == 1 && entity.protocol <= 5 && packet_name == "position" &&
                    event.original.context.direction == PacketDirection::ServerToClient) {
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
    if (entity.protocol <= 5 && event.original.context.direction == PacketDirection::ClientToServer &&
        (packet_name == "position" || packet_name == "position_look")) {
        const auto stance = coordinate(find_field(packet.fields, "stance"), event.original.payload, false);
        if (stance && (entity.observations.contains("Stance Y") || entity.observations.size() < MAXIMUM_ENTITY_OBSERVATIONS)) {
            entity.observations["Stance Y"] = {find_field(packet.fields, "stance")->value, string(packet_name), event.sequence, event.elapsed_us, false, {}};
        }
    }
}

void EntityTracker::invalidate_position(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket* packet) {
    if (!is_position_packet(packet_name) && packet_name != "login" && packet_name != "respawn" && packet_name != "entity_destroy" &&
        packet_name != "destroy_entity") {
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
    } else if (packet && packet_name != "login" && packet_name != "respawn") {
        const auto field = find_field(packet->fields, "entityId");
        if (field && field->offset <= packet->consumed && field->length <= packet->consumed - field->offset) {
            id = entity_identifier(field);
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

void EntityTracker::record(const PlayPacketEvent& event) {
    if (event.original.context.state == ProtocolState::Configuration) {
        record_metadata_configuration(event);
        return;
    }
    if (event.injected || event.delivery || event.interception || event.original.context.state != ProtocolState::Play) {
        return;
    }
    const auto name = get_play_packet_name(event.original.identifier, event.original.context);
    if (name == "start_configuration" && event.original.context.direction == PacketDirection::ServerToClient &&
        event.origin == PlayPacketOrigin::Received && !event.replay_of && !event.draft_id) {
        record_gap(event.sequence, "Minecraft configuration restarted");
        return;
    }
    if (!name || !is_relevant_packet(*name, event.original.context.direction)) {
        return;
    }
    if (limits.entities == 0 || event.original.payload.size() > limits.packet_bytes) {
        ++counters.skipped_packets;
        if (*name == "player_info") {
            invalidate_skins();
        }
        invalidate_position(event, *name, nullptr);
        invalidate_viewpoint(*name);
        invalidate_rotation(event, *name, nullptr);
        invalidate_observations(event, *name, nullptr);
        return;
    }
    const MinecraftPacket packet{event.original.identifier, event.original.payload};
    const auto decoded = decode_packet_structure(packet, event.original.context, ENTITY_PACKET_LIMITS);
    if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed != packet.payload.size()) {
        ++counters.skipped_packets;
        if (*name == "player_info") {
            invalidate_skins();
        }
        invalidate_position(event, *name, &decoded);
        invalidate_viewpoint(*name);
        invalidate_rotation(event, *name, &decoded);
        invalidate_observations(event, *name, &decoded);
        record_partial_reference(event, *name, decoded);
        return;
    }
    if (event.origin == PlayPacketOrigin::Received && !event.decode_error && !event.replay_of && !event.draft_id) {
        if (metadata_configuration_finished && viewpoint_session == event.session_id && viewpoint_protocol == event.original.context.protocol_version) {
            const auto generation = event.protocol_generation.value_or(0);
            if (generation == viewpoint_generation || (viewpoint_generation < std::numeric_limits<uint64_t>::max() && generation == viewpoint_generation + 1)) {
                viewpoint_generation = generation;
            }
            metadata_configuration_finished = false;
        }
        if ((!viewpoint_session.empty() && viewpoint_session != event.session_id) ||
            (viewpoint_generation && viewpoint_generation != event.protocol_generation.value_or(0)) ||
            (viewpoint_protocol && viewpoint_protocol != event.original.context.protocol_version)) {
            record_gap(event.sequence, "Connection or protocol generation changed");
        }
        viewpoint_session = event.session_id;
        viewpoint_protocol = event.original.context.protocol_version;
        viewpoint_generation = event.protocol_generation.value_or(0);
    }
    if (*name == "update_health") {
        EntityRecord* entity = local_id ? find_current(*local_id) : nullptr;
        if (entity && is_open(entity->state)) {
            append(*entity, event, *name, "vitals", record_observations(*entity, event, *name, decoded));
        }
    } else if (*name == "position" || (*name == "position_look" && event.original.context.direction == PacketDirection::ClientToServer)) {
        EntityRecord* entity = local_id ? find_current(*local_id) : nullptr;
        if (entity && is_open(entity->state)) {
            const bool first = !entity->position || !entity->position_issue.empty();
            record_position(*entity, event, *name, decoded);
            append(*entity, event, *name, first ? "first_position" : "position", summarize_packet(decoded));
        }
    } else if (*name == "player_info") {
        record_profiles(event, decoded);
        record_player_latency(event, decoded);
    } else if (*name == "player_remove") {
        record_profile_removals(event, decoded);
    } else if (*name == "login" || *name == "respawn") {
        record_world_change(event, *name, decoded);
    } else if (is_spawn_packet(*name)) {
        record_spawn(event, *name, decoded);
    } else {
        record_references(event, *name, decoded);
    }
    record_viewpoint(event, *name, decoded);
}

EntityTrackerStats EntityTracker::stats() const {
    auto result = counters;
    result.entities = entities.size();
    result.profiles = profiles.size();
    result.history = timeline.size();
    return result;
}

EntitySnapshot EntityTracker::snapshot(string_view filter, bool include_removed, std::size_t maximum_entries, std::span<const string> named_uuids) const {
    EntitySnapshot result;
    result.enabled = true;
    result.stats = stats();
    result.orientation = orientation;
    result.session = viewpoint_session;
    result.protocol_generation = viewpoint_generation;
    result.world_sequence = world_sequence;
    result.dimension = dimension;
    if (local_id) {
        const auto lifetime = current.find(*local_id);
        if (lifetime != current.end()) {
            const auto found = entities.find(lifetime->second);
            if (found != entities.end() && found->second.local_player && found->second.world == world && is_open(found->second.state)) {
                result.local_player = found->second;
            }
        }
    }
    const string folded_filter = ascii_lowercase(filter);
    string_view query = folded_filter;
    EntitySearch search = EntitySearch::Any;
    if (query.starts_with("id:")) {
        search = EntitySearch::Id;
        query.remove_prefix(3);
    } else if (query.starts_with("name:")) {
        search = EntitySearch::Name;
        query.remove_prefix(5);
    } else if (query.starts_with("uuid:")) {
        search = EntitySearch::Uuid;
        query.remove_prefix(5);
    } else if (query.starts_with("type:")) {
        search = EntitySearch::Type;
        query.remove_prefix(5);
    } else if (!query.empty()) {
        auto digits = query;
        if (digits.starts_with('-')) {
            digits.remove_prefix(1);
        }
        const bool numeric = !digits.empty() && std::ranges::all_of(digits, [](unsigned char value) { return value >= '0' && value <= '9'; });
        if (numeric) {
            search = EntitySearch::Id;
        }
    }
    int32_t requested_id = 0;
    if (search == EntitySearch::Id) {
        const auto parsed = std::from_chars(query.data(), query.data() + query.size(), requested_id);
        if (parsed.ec != std::errc{} || parsed.ptr != query.data() + query.size()) {
            return result;
        }
    }
    if (search == EntitySearch::Id && !include_removed) {
        const auto lifetime = current.find(requested_id);
        if (lifetime != current.end()) {
            const auto found = entities.find(lifetime->second);
            if (found != entities.end() && found->second.world == world && is_open(found->second.state)) {
                result.matches = 1;
                if (maximum_entries) {
                    result.entries.push_back(found->second);
                }
            }
        }
        return result;
    }
    vector<const EntityRecord*> selected;
    for (const auto& [generation, entity] : entities) {
        if (!include_removed && !is_open(entity.state)) {
            continue;
        }
        const bool named_match = (search == EntitySearch::Any || search == EntitySearch::Name) && entity.uuid &&
            std::ranges::find(named_uuids, *entity.uuid) != named_uuids.end();
        if (named_match || matches_entity(entity, search, query, requested_id)) {
            selected.push_back(&entity);
        }
    }
    result.matches = selected.size();
    std::ranges::sort(selected, [](const EntityRecord* left, const EntityRecord* right) {
        if (left->last_sequence == right->last_sequence) {
            return left->generation > right->generation;
        }
        return left->last_sequence > right->last_sequence;
    });
    for (const EntityRecord* entity : selected) {
        if (result.entries.size() >= std::min(maximum_entries, size_t{1024})) {
            break;
        }
        result.entries.push_back(*entity);
    }
    return result;
}

EntityHistorySnapshot EntityTracker::history(int32_t id, uint64_t generation) const {
    EntityHistorySnapshot result;
    result.enabled = true;
    result.stats = stats();
    for (auto entry = entities.rbegin(); entry != entities.rend(); ++entry) {
        const EntityRecord& entity = entry->second;
        if (entity.id != id || (generation != 0 && entity.generation != generation)) {
            continue;
        }
        ++result.matching_lifetimes;
        if (result.lifetimes.size() < MAXIMUM_HISTORY_LIFETIMES) {
            result.lifetimes.push_back(entity);
        }
    }
    for (auto entry = timeline.rbegin(); entry != timeline.rend(); ++entry) {
        if (entry->id != id || (generation != 0 && entry->generation != generation)) {
            continue;
        }
        ++result.matching_events;
        if (result.entries.size() < MAXIMUM_HISTORY_EVENTS) {
            result.entries.push_back(*entry);
        }
    }
    return result;
}

}
