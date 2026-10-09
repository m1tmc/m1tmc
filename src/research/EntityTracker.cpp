#include "research/EntityTracker.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <charconv>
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
using std::uint64_t;
using std::vector;

namespace {

bool open(EntityState state) {
    return state == EntityState::Spawned || state == EntityState::ReferenceOnly;
}

const PacketField* field(const vector<PacketField>& fields, string_view name) {
    const auto found = std::ranges::find_if(fields, [&](const auto& item) { return item.name == name; });
    return found == fields.end() ? nullptr : &*found;
}

optional<int32_t> identifier(const PacketField* item) {
    if (!item || !item->integer || *item->integer < 0 || *item->integer > std::numeric_limits<int32_t>::max()) return {};
    return static_cast<int32_t>(*item->integer);
}

optional<string> profile_name(const PacketField* item, const vector<byte>& payload) {
    if (!item || !item->encoding || item->encoding->kind != "string" || item->offset > payload.size() || item->length > payload.size() - item->offset) return {};
    size_t length = 0;
    for (size_t prefix = 0; prefix < std::min(item->length, size_t{5}); ++prefix) {
        const auto part = to_integer<unsigned int>(payload[item->offset + prefix]);
        length |= static_cast<size_t>(part & 0x7f) << (prefix * 7);
        if (part & 0x80) continue;
        if (length == 0 || length > 64 || length != item->length - prefix - 1) return {};
        string result;
        for (size_t index = 0; index < length; ++index) result += static_cast<char>(payload[item->offset + prefix + 1 + index]);
        return result;
    }
    return {};
}

string summary(const StructuredPacket& packet) {
    string result;
    for (const auto& item : packet.fields) {
        if (!item.children.empty() || item.value == "no bytes") continue;
        if (!result.empty()) result += ", ";
        result += item.name + "=" + item.value;
        if (result.size() > 384) { result.resize(384); result += "..."; break; }
    }
    return result;
}

string folded(string_view value) {
    string result(value);
    for (auto& character : result) if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
    return result;
}

bool relevant(string_view name, PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return name == "use_entity" || name == "entity_action" || name == "query_entity_nbt" || name == "pick_item_from_entity";
    }
    static constexpr string_view names[]{"spawn_entity", "player_info", "player_remove", "entity_destroy", "login", "respawn", "entity_status", "sync_entity_position", "rel_entity_move", "entity_move_look", "entity_look", "remove_entity_effect", "entity_head_rotation", "camera", "entity_metadata", "attach_entity", "entity_velocity", "entity_equipment", "set_passengers", "entity_sound_effect", "collect", "entity_teleport", "entity_update_attributes", "entity_effect", "damage_event", "hurt_animation"};
    return std::ranges::find(names, name) != std::end(names);
}

}

string_view entity_state_name(EntityState state) {
    switch (state) {
        case EntityState::ReferenceOnly: return "reference_only";
        case EntityState::Spawned: return "spawned";
        case EntityState::Removed: return "removed";
        case EntityState::Superseded: return "superseded";
        case EntityState::WorldReset: return "world_reset";
    }
    return "unknown";
}

EntityTracker::EntityTracker(EntityTrackerLimits limits) : limits(limits) {}

void EntityTracker::set_local_profile(string name, const std::array<byte, 16>& uuid) {
    if (name.empty() || name.size() > 64) return;
    ostringstream output;
    for (size_t index = 0; index < uuid.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) output << '-';
        output << std::hex << std::setfill('0') << std::setw(2) << to_integer<unsigned int>(uuid[index]);
    }
    local_uuid = output.str();
    local_name = move(name);
}

EntityRecord* EntityTracker::find_current(int32_t id) {
    const auto found = current.find(id);
    return found == current.end() ? nullptr : &entities.at(found->second);
}

EntityRecord* EntityTracker::create(int32_t id, const PlayPacketEvent& event) {
    if (!limits.entities) return nullptr;
    while (entities.size() >= limits.entities) {
        const auto oldest = entities.begin();
        const auto selected = current.find(oldest->second.id);
        if (selected != current.end() && selected->second == oldest->first) current.erase(selected);
        entities.erase(oldest);
        ++counters.evicted_entities;
    }
    EntityRecord record;
    record.id = id;
    record.generation = next_generation++;
    record.world = world ? world : (world = 1);
    record.first_sequence = record.last_sequence = event.sequence;
    current[id] = record.generation;
    return &entities.emplace(record.generation, move(record)).first->second;
}

EntityRecord* EntityTracker::reference(int32_t id, const PlayPacketEvent& event) {
    auto* existing = find_current(id);
    return existing && open(existing->state) ? existing : create(id, event);
}

void EntityTracker::append(EntityRecord& entity, const PlayPacketEvent& event, string_view packet_name, string action, string detail) {
    entity.last_sequence = event.sequence;
    if (!limits.history) return;
    if (timeline.size() == limits.history) { timeline.pop_front(); ++counters.evicted_history; }
    timeline.push_back({entity.id, entity.generation, entity.world, event.sequence, event.elapsed_us, event.original.context.direction, event.original.identifier, string(packet_name), move(action), move(detail), entity.uuid, entity.name});
}

void EntityTracker::apply_profile(EntityRecord& entity) {
    if (!entity.uuid) return;
    if (const auto found = profiles.find(*entity.uuid); found != profiles.end()) {
        entity.name = found->second.name;
        entity.name_source = "player_info";
        entity.name_sequence = found->second.sequence;
    } else if (entity.local_player && local_uuid == entity.uuid && local_name) {
        entity.name = local_name;
        entity.name_source = "client_login";
        entity.name_sequence = 0;
    }
}

void EntityTracker::remember_profile(const string& uuid, const string& name, const PlayPacketEvent& event) {
    if (limits.profiles) {
        if (!profiles.contains(uuid)) {
            while (profiles.size() >= limits.profiles) {
                profiles.erase(profile_order.front());
                profile_order.pop_front();
                ++counters.evicted_profiles;
            }
            profile_order.push_back(uuid);
        }
        profiles[uuid] = {name, event.sequence};
    }
    for (auto& [generation, entity] : entities) {
        if (!open(entity.state) || entity.uuid != uuid) continue;
        entity.name = name;
        entity.name_source = "player_info";
        entity.name_sequence = event.sequence;
        append(entity, event, "player_info", "profile", "UUID matched profile name");
    }
}

void EntityTracker::reset_world(const PlayPacketEvent& event, string_view packet_name) {
    for (auto& [generation, entity] : entities) {
        if (!open(entity.state)) continue;
        entity.state = EntityState::WorldReset;
        append(entity, event, packet_name, "world_reset", "World lifecycle boundary; previous entity mapping closed");
    }
    current.clear();
    ++world;
}

void EntityTracker::record(const PlayPacketEvent& event) {
    if (event.injected || event.delivery || event.interception || event.original.context.state != ProtocolState::Play) return;
    const auto name = get_play_packet_name(event.original.identifier, event.original.context);
    if (!name || !relevant(*name, event.original.context.direction)) return;
    if (!limits.entities || event.original.payload.size() > limits.packet_bytes) { ++counters.skipped_packets; return; }
    const MinecraftPacket packet{event.original.identifier, event.original.payload};
    const auto decoded = decode_packet_structure(packet, event.original.context, {8192, 32, 1024});
    if (decoded.status != StructuredDecodeStatus::Complete || decoded.consumed != packet.payload.size()) {
        ++counters.skipped_packets;
        const bool lifecycle = *name == "spawn_entity" || *name == "player_info" || *name == "player_remove" || *name == "entity_destroy" || *name == "login" || *name == "respawn";
        const auto* prefix = field(decoded.fields, "entityId");
        const auto id = identifier(prefix);
        if (!lifecycle && decoded.status == StructuredDecodeStatus::Partial && id && prefix->encoding && prefix->length && prefix->offset <= decoded.consumed && prefix->length <= decoded.consumed - prefix->offset) {
            if (auto* entity = reference(*id, event)) {
                ++counters.partial_references;
                append(*entity, event, *name, "partial_reference", "Validated entity-ID prefix; body undecoded: " + decoded.message);
            }
        }
        return;
    }
    if (*name == "player_info") {
        const auto* action = field(decoded.fields, "action");
        const auto* add = action ? field(action->children, "add_player") : nullptr;
        if (!add || !add->integer || !*add->integer) return;
        const auto* data = field(decoded.fields, "data");
        if (!data) { ++counters.skipped_packets; return; }
        vector<std::pair<string, string>> updates;
        for (const auto& item : data->children) {
            if (!item.name.starts_with('[')) continue;
            const auto* uuid = field(item.children, "uuid");
            const auto* profile = field(item.children, "player");
            const auto profile_value = profile ? profile_name(field(profile->children, "name"), packet.payload) : optional<string>{};
            if (!uuid || uuid->length != 16 || !profile_value) { ++counters.skipped_packets; return; }
            updates.emplace_back(uuid->value, *profile_value);
        }
        for (const auto& [uuid, value] : updates) remember_profile(uuid, value, event);
        return;
    }
    if (*name == "player_remove") {
        const auto* players = field(decoded.fields, "players");
        if (!players) { ++counters.skipped_packets; return; }
        for (const auto& player : players->children) {
            if (!player.name.starts_with('[')) continue;
            for (auto& [generation, entity] : entities) {
                if (open(entity.state) && entity.uuid == player.value) append(entity, event, *name, "profile_removed", "Profile removed; no entity despawn observed");
            }
        }
        return;
    }
    if (*name == "login" || *name == "respawn") {
        const auto id = *name == "login" ? identifier(field(decoded.fields, "entityId")) : local_id;
        if (*name == "login" && !id) { ++counters.skipped_packets; return; }
        reset_world(event, *name);
        if (!id) return;
        local_id = id;
        if (auto* entity = create(*id, event)) {
            entity->state = EntityState::Spawned;
            entity->local_player = true;
            entity->uuid = local_uuid;
            apply_profile(*entity);
            append(*entity, event, *name, "local_player", summary(decoded));
        }
        return;
    }
    if (*name == "spawn_entity") {
        const auto id = identifier(field(decoded.fields, "entityId"));
        const auto type = identifier(field(decoded.fields, "type"));
        const auto* uuid = field(decoded.fields, "objectUUID");
        if (!id || !type || !uuid || uuid->length != 16) { ++counters.skipped_packets; return; }
        auto* entity = find_current(*id);
        if (entity && open(entity->state)) {
            entity->state = EntityState::Superseded;
            append(*entity, event, *name, "superseded", "Spawn establishes a new lifetime for this entity ID");
        }
        entity = create(*id, event);
        if (!entity) return;
        entity->state = EntityState::Spawned;
        entity->uuid = uuid->value;
        entity->type_id = type;
        apply_profile(*entity);
        append(*entity, event, *name, "spawn", summary(decoded));
        return;
    }
    vector<int32_t> targets;
    const auto add = [&](const PacketField* item) {
        if (const auto id = identifier(item); id && std::ranges::find(targets, *id) == targets.end()) targets.push_back(*id);
    };
    if (*name == "entity_destroy") {
        const auto* ids = field(decoded.fields, "entityIds");
        if (ids) for (const auto& item : ids->children) if (item.name.starts_with('[')) add(&item);
    } else if (*name == "collect") {
        add(field(decoded.fields, "collectedEntityId"));
        add(field(decoded.fields, "collectorEntityId"));
    } else {
        add(field(decoded.fields, *name == "use_entity" ? "target" : *name == "camera" ? "cameraId" : "entityId"));
        if (*name == "attach_entity") add(field(decoded.fields, "vehicleId"));
        if (*name == "set_passengers") {
            if (const auto* passengers = field(decoded.fields, "passengers")) for (const auto& item : passengers->children) if (item.name.starts_with('[')) add(&item);
        }
    }
    const auto detail = summary(decoded);
    for (const auto id : targets) {
        auto* entity = *name == "entity_destroy" ? find_current(id) : reference(id, event);
        if (!entity) entity = create(id, event);
        if (!entity) continue;
        if (*name == "entity_destroy") entity->state = EntityState::Removed;
        append(*entity, event, *name, *name == "entity_destroy" ? "remove" : "reference", detail);
    }
}

EntityTrackerStats EntityTracker::stats() const {
    auto result = counters;
    result.entities = entities.size();
    result.profiles = profiles.size();
    result.history = timeline.size();
    return result;
}

EntitySnapshot EntityTracker::snapshot(string_view filter, bool include_removed) const {
    EntitySnapshot result;
    result.enabled = true;
    result.stats = stats();
    const auto match = folded(filter);
    string_view query = match;
    enum class Search { Any, Id, Name, Uuid };
    Search search = Search::Any;
    if (query.starts_with("id:")) { search = Search::Id; query.remove_prefix(3); }
    else if (query.starts_with("name:")) { search = Search::Name; query.remove_prefix(5); }
    else if (query.starts_with("uuid:")) { search = Search::Uuid; query.remove_prefix(5); }
    else if (!query.empty()) {
        auto digits = query;
        if (digits.starts_with('-')) digits.remove_prefix(1);
        if (!digits.empty() && std::ranges::all_of(digits, [](unsigned char value) { return value >= '0' && value <= '9'; })) search = Search::Id;
    }
    int32_t requested_id = 0;
    if (search == Search::Id) {
        const auto parsed = std::from_chars(query.data(), query.data() + query.size(), requested_id);
        if (parsed.ec != std::errc{} || parsed.ptr != query.data() + query.size()) return result;
    }
    vector<const EntityRecord*> selected;
    for (const auto& [generation, entity] : entities) {
        if (!include_removed && !open(entity.state)) continue;
        if (search == Search::Id && entity.id != requested_id) continue;
        if (search == Search::Name && (!entity.name || folded(*entity.name).find(query) == string::npos)) continue;
        if (search == Search::Uuid && (!entity.uuid || entity.uuid->find(query) == string::npos)) continue;
        if (search == Search::Any && !query.empty() && folded(entity.name.value_or("")).find(query) == string::npos && entity.uuid.value_or("").find(query) == string::npos) continue;
        selected.push_back(&entity);
    }
    result.matches = selected.size();
    std::ranges::sort(selected, [](const auto* left, const auto* right) { return left->last_sequence == right->last_sequence ? left->generation > right->generation : left->last_sequence > right->last_sequence; });
    for (const auto* entity : selected) {
        if (result.entries.size() == 50) break;
        result.entries.push_back(*entity);
    }
    return result;
}

EntityHistorySnapshot EntityTracker::history(int32_t id, uint64_t generation) const {
    EntityHistorySnapshot result;
    result.enabled = true;
    result.stats = stats();
    for (auto entry = entities.rbegin(); entry != entities.rend(); ++entry) {
        if (entry->second.id != id || (generation && entry->first != generation)) continue;
        ++result.matching_lifetimes;
        if (result.lifetimes.size() < 20) result.lifetimes.push_back(entry->second);
    }
    for (auto entry = timeline.rbegin(); entry != timeline.rend(); ++entry) {
        if (entry->id != id || (generation && entry->generation != generation)) continue;
        ++result.matching_events;
        if (result.entries.size() < 40) result.entries.push_back(*entry);
    }
    return result;
}

}
