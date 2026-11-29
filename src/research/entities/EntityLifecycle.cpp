// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "codec/PacketReader.hpp"
#include "protocol/ChunkPacketDecoder.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "research/entities/EntityPackets.hpp"

#include <algorithm>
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

using entity_packets::nonnegative_integer;
using entity_packets::summarize_packet;

constexpr size_t MAXIMUM_PROFILE_NAME_BYTES = 64;

optional<string> read_profile_name(const PacketField* field, const vector<byte>& payload, size_t maximum = MAXIMUM_PROFILE_NAME_BYTES) {
    if (!field || !field->encoding || field->encoding->kind != "string") {
        return {};
    }

    if (field->offset > payload.size() || field->length > payload.size() - field->offset) {
        return {};
    }

    PacketReader input{std::span(payload).subspan(field->offset, field->length)};
    const auto name = input.read_string(maximum);

    return name && !name->empty() && !input.has_remaining_data() ? optional<string>{*name} : std::nullopt;
}

optional<EntitySkin> read_skin(const vector<PacketField>& fields, const vector<byte>& payload, uint64_t sequence) {
    const auto* properties = find_field_in_anonymous_groups(fields, "properties");

    if (!properties) {
        properties = find_field_in_anonymous_groups(fields, "data");
    }

    if (!properties) {
        return {};
    }

    optional<EntitySkin> result;

    for (const auto& property : properties->children) {
        if (!property.name.starts_with('[') || read_profile_name(find_field_in_anonymous_groups(property.children, "name"), payload) != "textures") {
            continue;
        }

        if (result) {
            return EntitySkin{{}, sequence, false, "Duplicate texture properties"};
        }

        const auto value = read_profile_name(find_field_in_anonymous_groups(property.children, "value"), payload, MAXIMUM_ENTITY_TEXTURE_BYTES);
        result = EntitySkin{value.value_or(""), sequence, false, value ? "" : "Texture property unavailable or exceeds 4096 bytes"};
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
        if (
            digit == 8 ||
            digit == 12 ||
            digit == 16 ||
            digit == 20
        ) {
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

}

void EntityTracker::set_local_profile(string name, const std::array<byte, 16>& uuid) {
    if (name.empty() || name.size() > MAXIMUM_PROFILE_NAME_BYTES) {
        return;
    }

    ostringstream output;

    for (size_t index = 0; index < uuid.size(); ++index) {
        if (
            index == 4 ||
            index == 6 ||
            index == 8 ||
            index == 10
        ) {
            output << '-';
        }

        output << std::hex << std::setfill('0') << std::setw(2) << to_integer<unsigned int>(uuid[index]);
    }

    local_uuid = output.str();
    local_name = move(name);
}

void EntityTracker::record_world_change(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    auto id = local_id;

    if (packet_name == "login") {
        id = nonnegative_integer(find_field_in_anonymous_groups(packet.fields, "entityId"));

        if (!id) {
            ++counters.skipped_packets;
            return;
        }
    }

    reset_world(event, packet_name);
    world_sequence = event.sequence;
    const auto* definition = get_protocol_definition(event.original.context.protocol_version);
    dimension = definition && definition->chunks ? decode_world_name(packet, event.original.payload, *definition->chunks, 512).value_or("") : "";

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

void EntityTracker::record_spawn(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    const auto id = nonnegative_integer(find_field_in_anonymous_groups(packet.fields, "entityId"));

    if (!id) {
        ++counters.skipped_packets;
        return;
    }

    const auto& original = event.original;
    const auto* type_field = find_field_in_anonymous_groups(packet.fields, "type");
    auto type = nonnegative_integer(type_field);

    if (
        original.context.protocol_version <= 47 &&
        packet_name == "spawn_entity" &&
        type_field &&
        type_field->integer &&
        type_field->encoding &&
        type_field->encoding->kind == "i8"
    ) {
        type = static_cast<int32_t>(*type_field->integer);
    }

    const PacketField* uuid = find_field_in_anonymous_groups(packet.fields, "objectUUID");

    if (!uuid) {
        uuid = find_field_in_anonymous_groups(packet.fields, "playerUUID");
    }

    if (!uuid) {
        uuid = find_field_in_anonymous_groups(packet.fields, "entityUUID");
    }

    const auto identity = entity_uuid(uuid, original.payload);
    const auto legacy_identity = original.context.protocol_version <= 5 ? read_profile_name(uuid, original.payload) : std::nullopt;
    const auto name_field = find_field_in_anonymous_groups(packet.fields, "playerName");
    const auto name = read_profile_name(name_field, original.payload);
    const bool needs_type = packet_name == "spawn_entity" || packet_name == "spawn_entity_living";

    if ((needs_type && !type) || (uuid && !identity && !legacy_identity) || (name_field && !name)) {
        ++counters.skipped_packets;
        return;
    }

    if (auto* previous = find_current(*id); previous && is_open(previous->state)) {
        previous->state = EntityState::Superseded;
        append(*previous, event, packet_name, "superseded", "Spawn establishes a new lifetime for this entity ID");
    }

    auto* entity = create(*id, event);

    if (!entity) {
        return;
    }

    entity->state = EntityState::Spawned;
    entity->uuid = identity;
    entity->type_id = type;

    if (type) {
        const auto* data = find_field_in_anonymous_groups(packet.fields, "objectData");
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
            entity->observations["Legacy player ID"] = {*legacy_identity, string(packet_name), event.sequence, event.elapsed_us, false, {}};
        } else {
            ++entity->omitted_observations;
        }

        entity->skin = read_skin(packet.fields, original.payload, event.sequence);
    }

    append(*entity, event, packet_name, "spawn", summarize_packet(packet, observations));
}

void EntityTracker::record_profiles(const PlayPacketEvent& event, const StructuredPacket& packet) {
    if (event.original.context.protocol_version <= 5) {
        const auto name = read_profile_name(find_field_in_anonymous_groups(packet.fields, "playerName"), event.original.payload);
        const auto* online = find_field_in_anonymous_groups(packet.fields, "online");
        const auto* ping = find_field_in_anonymous_groups(packet.fields, "ping");

        if (
            !name ||
            !online ||
            !online->integer ||
            !ping ||
            !ping->integer
        ) {
            return;
        }

        for (const auto& [id, lifetime] : current) {
            auto& entity = entities.at(lifetime);

            if (entity.state != EntityState::Spawned || entity.type_name != "player" || entity.name != name) {
                continue;
            }

            const string key = "Player list (name match)";

            if (entity.observations.contains(key) || entity.observations.size() < MAXIMUM_ENTITY_OBSERVATIONS) {
                entity.observations[key] = {
                    string(*online->integer ? "online" : "offline") + "; ping " + to_string(*ping->integer) + " ms",
                    "player_info",
                    event.sequence,
                    event.elapsed_us,
                    false,
                    {}
                };
                append(entity, event, "player_info", "profile", "Name-only player-list evidence; no UUID association");
            }
        }

        return;
    }

    const PacketField* action = find_field_in_anonymous_groups(packet.fields, "action");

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

    const PacketField* add_player = find_field_in_anonymous_groups(action->children, "add_player");
    const bool adding = action_name == "add_player" || (add_player && add_player->integer && *add_player->integer != 0);

    if (!adding) {
        return;
    }

    const PacketField* data = find_field_in_anonymous_groups(packet.fields, "data");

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

        const PacketField* uuid = find_field_in_anonymous_groups(item.children, "uuid");
        const PacketField* profile = find_field_in_anonymous_groups(item.children, "player");
        const auto name = read_profile_name(find_field_in_anonymous_groups(profile ? profile->children : item.children, "name"), event.original.payload);

        if (!uuid || uuid->length != 16 || !name) {
            ++counters.skipped_packets;
            invalidate_skins();
            return;
        }

        auto skin = read_skin(profile ? profile->children : item.children, event.original.payload, event.sequence);
        updates.emplace_back(uuid->value, Profile{*name, event.sequence, move(skin), {}});
    }

    for (const auto& [uuid, profile] : updates) {
        remember_profile(uuid, profile.name, profile.skin, event);
    }
}

void EntityTracker::record_player_latency(const PlayPacketEvent& event, const StructuredPacket& packet) {
    if (
        event.origin != PlayPacketOrigin::Received ||
        event.decode_error ||
        event.replay_of ||
        event.draft_id
    ) {
        return;
    }

    const auto* action = find_field_in_anonymous_groups(packet.fields, "action");

    if (!action) {
        return;
    }

    bool latency_update = false;

    if (const auto* flag = find_field_in_anonymous_groups(action->children, "update_latency")) {
        latency_update = flag->integer && *flag->integer != 0;
    } else if (action->integer && action->encoding) {
        const auto choice = action->encoding->choices.find(to_string(*action->integer));
        latency_update = choice != action->encoding->choices.end() && (choice->second == "update_latency" || choice->second == "add_player");
    }

    const auto* data = find_field_in_anonymous_groups(packet.fields, "data");

    if (!latency_update || !data) {
        return;
    }

    vector<std::pair<string, PlayerLatency>> updates;

    for (const auto& item : data->children) {
        if (!item.name.starts_with('[')) {
            continue;
        }

        const auto uuid = entity_uuid(find_field_in_anonymous_groups(item.children, "uuid"), event.original.payload);
        const auto* latency = find_field_in_anonymous_groups(item.children, "latency");

        if (!latency) {
            latency = find_field_in_anonymous_groups(item.children, "ping");
        }

        if (
            !uuid ||
            !latency ||
            !latency->integer ||
            *latency->integer < 0 ||
            *latency->integer > std::numeric_limits<int32_t>::max()
        ) {
            invalidate_skins();
            ++counters.skipped_packets;
            return;
        }

        updates.push_back({*uuid, {static_cast<int32_t>(*latency->integer), event.sequence, event.elapsed_us, false, event.received_at}});
    }

    for (const auto& [uuid, latency] : updates) {
        if (limits.profiles) {
            retain_profile(uuid).latency = latency;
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
    const PacketField* players = find_field_in_anonymous_groups(packet.fields, "players");

    if (!players) {
        players = find_field_in_anonymous_groups(packet.fields, "data");
    }

    if (!players) {
        ++counters.skipped_packets;
        return;
    }

    for (const PacketField& player : players->children) {
        if (!player.name.starts_with('[')) {
            continue;
        }

        const auto field = player.encoding ? &player : find_field_in_anonymous_groups(player.children, "uuid");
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

    if (
        !entity.name &&
        entity.local_player &&
        local_uuid == entity.uuid &&
        local_name
    ) {
        entity.name = local_name;
        entity.name_source = "client_login";
        entity.name_sequence = 0;
    }
}

EntityTracker::Profile& EntityTracker::retain_profile(const string& uuid) {
    if (!profiles.contains(uuid)) {
        while (profiles.size() >= limits.profiles) {
            profiles.erase(profile_order.front());
            profile_order.pop_front();
            ++counters.evicted_profiles;
        }

        profile_order.push_back(uuid);
    }

    return profiles[uuid];
}

void EntityTracker::remember_profile(const string& uuid, const string& name, const optional<EntitySkin>& skin, const PlayPacketEvent& event) {
    if (limits.profiles > 0) {
        auto& profile = retain_profile(uuid);
        profile = {name, event.sequence, skin, profile.latency};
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

}
