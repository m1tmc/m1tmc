// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiEntities.hpp"

#include "research/EntityGeometry.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/components/TuiLayout.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <iomanip>
#include <cmath>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::getline;
using std::int32_t;
using std::istringstream;
using std::min;
using std::move;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_ENTITY_INSPECTION_BYTES = 64 * 1024;
constexpr size_t MAXIMUM_ENTITY_DETAIL_LINES = 8192;
constexpr size_t MAXIMUM_ENTITY_FILTER_CHARACTERS = 128;
constexpr size_t MAXIMUM_DISPLAYED_LIFETIMES = 20;

string packet_id(int32_t identifier) {
    ostringstream output;
    output << "0x" << std::hex << identifier;
    return output.str();
}

string elapsed(std::int64_t microseconds) {
    ostringstream output;
    output << std::fixed << std::setprecision(3) << static_cast<double>(microseconds) / 1000000 << "s";
    return output.str();
}

string entity_type_label(const EntityRecord& entity) {
    if (!entity.type_name) {
        return entity.type_id ? "Unidentified type #" + to_string(*entity.type_id) : "Type not observed";
    }
    string label = *entity.type_name;
    bool capitalize = true;
    for (auto& character : label) {
        if (character == '_') {
            character = ' ';
            capitalize = true;
        } else {
            if (capitalize && character >= 'a' && character <= 'z') {
                character -= 'a' - 'A';
            }
            capitalize = false;
        }
    }
    return label;
}

string entity_label(const EntityRecord& entity) {
    if (entity.name) {
        return *entity.name + (entity.type_name ? " (" + entity_type_label(entity) + ')' : "");
    }
    for (const auto& [key, observation] : entity.observations) {
        if (observation.meaning && observation.meaning->primary_identity) {
            return observation.meaning->value + (observation.stale ? " [stale]" : "") + " (" + entity_type_label(entity) + ')';
        }
    }
    return entity_type_label(entity);
}

bool closed_lifetime(EntityState state) {
    return state == EntityState::Removed || state == EntityState::Superseded || state == EntityState::WorldReset || state == EntityState::EvidenceGap;
}

string compact_position(const EntityPosition& position) {
    ostringstream output;
    output << std::fixed << std::setprecision(2) << position.x << ", " << position.y << ", " << position.z;
    return output.str();
}

string event_label(const EntityHistoryEntry& event) {
    if (event.action == "spawn") {
        return "Spawned";
    }
    if (event.action == "remove") {
        return "Despawned";
    }
    if (event.action == "superseded") {
        return "ID reused; lifetime closed";
    }
    if (event.action == "world_reset") {
        return "World changed; lifetime closed";
    }
    if (event.action == "first_position") {
        return "Position observed";
    }
    if (event.action == "position") {
        return event.packet_name == "entity_teleport" ? "Teleported" : "Movement";
    }
    if (event.action == "partial_reference") {
        return "Partially decoded packet";
    }
    if (event.packet_name == "entity_metadata") {
        return "Metadata";
    }
    if (event.packet_name == "entity_equipment") {
        return "Equipment";
    }
    if (event.packet_name == "entity_effect") {
        return "Effect received";
    }
    if (event.packet_name == "remove_entity_effect") {
        return "Effect removed";
    }
    if (event.action == "local_player") {
        return "Local player";
    }
    if (event.action == "profile") {
        return "Player identified";
    }
    if (event.action == "vitals") {
        return "Vitals";
    }
    return event.packet_name;
}

string event_summary(const EntityHistoryEntry& event) {
    if (event.action == "position" || event.action == "first_position" || event.action == "spawn") {
        if (!event.position_issue.empty()) {
            return "Position unavailable: " + event.position_issue;
        }
        if (event.position) {
            return "XYZ: " + compact_position(*event.position);
        }
        return "Position not observed";
    }
    return event.detail;
}

void overview_observations(vector<string>& lines, const EntityRecord& entity, bool paused) {
    auto show = [&](const EntityObservation& observation) {
        const auto& meaning = *observation.meaning;
        lines.push_back(meaning.label + ": " + meaning.value + (observation.stale || closed_lifetime(entity.state) ? " [stale]" : "") +
            (paused ? " [snapshot]" : ""));
    };
    const std::pair<EntityObservationGroup, string_view> groups[]{{EntityObservationGroup::Contents, "Contents"}, {EntityObservationGroup::Vitals, "Vitals"},
        {EntityObservationGroup::Appearance, "Appearance"}, {EntityObservationGroup::State, "Observed state"}, {EntityObservationGroup::Relationships, "Relationships"},
        {EntityObservationGroup::Effects, "Effects (received observations)"}, {EntityObservationGroup::Equipment, "Equipment (observed)"}};
    for (const auto& [group, title] : groups) {
        bool heading = false;
        const string_view first = group == EntityObservationGroup::Vitals ? "Health" : group == EntityObservationGroup::State ? "Metadata: pose" : "";
        auto append = [&](const EntityObservation& observation) {
            if (!observation.meaning || observation.meaning->group != group) {
                return;
            }
            if (!heading) {
                lines.emplace_back("");
                lines.emplace_back(title);
                heading = true;
            }
            show(observation);
        };
        if (const auto found = entity.observations.find(string(first)); found != entity.observations.end()) {
            append(found->second);
        }
        for (const auto& [key, observation] : entity.observations) {
            if (key != first) {
                append(observation);
            }
        }
        if (heading && group == EntityObservationGroup::Effects) {
            lines.emplace_back("Effect expiry is not tracked.");
        }
    }
    const auto raw = std::ranges::count_if(entity.observations, [](const auto& entry) { return !entry.second.meaning; });
    if (raw) {
        lines.emplace_back("");
        lines.push_back("Uninterpreted observations: " + to_string(raw) + " | decoded values; meaning unverified");
        for (const auto& [key, observation] : entity.observations) {
            if (!observation.meaning) {
                lines.push_back(key + ": " + observation.value + (observation.stale || closed_lifetime(entity.state) ? " [stale]" : "") +
                    (paused ? " [snapshot]" : ""));
            }
        }
    }
    if (entity.observations.empty()) {
        lines.emplace_back("No state, effects or equipment observed yet.");
    }
}

void position_lines(vector<string>& lines, const optional<EntityPosition>& position, string_view issue, EntityState state, bool paused) {
    if (!position) {
        lines.emplace_back("XYZ: unknown; no absolute position observed");
    } else {
        ostringstream output;
        output << std::setprecision(17) << "XYZ: x=" << position->x << " y=" << position->y << " z=" << position->z;
        lines.push_back(output.str());
    }
    string status = "Position: last observed";
    if (closed_lifetime(state)) {
        status = string(position ? "Position: stale; lifetime " : "Position: unknown; lifetime ") + string(entity_state_name(state));
    } else if (!issue.empty()) {
        status = "Position: " + string(position ? "stale; " : "unknown; ") + string(issue);
    } else if (!position) {
        status = "Position: unknown";
    }
    if (paused) {
        status += " | paused snapshot";
    }
    lines.push_back(move(status));
    if (position) {
        lines.push_back("Position evidence: " + position->packet_name + " @ sequence " + to_string(position->sequence) + " | " + elapsed(position->elapsed_us));
        lines.push_back(string(position->direction == PacketDirection::ClientToServer ? "Client-reported" : "Server-reported") +
            (position->relative ? " | relative update | absolute baseline #" + to_string(position->anchor_sequence) : " | absolute update"));
    }
}

void observation_lines(vector<string>& lines, const EntityRecord& entity, bool paused) {
    lines.emplace_back("");
    lines.emplace_back("Latest lifetime observations | received originals");
    auto show = [&](const string& key) {
        const auto found = entity.observations.find(key);
        if (found == entity.observations.end()) {
            lines.push_back(key + ": unknown (not observed)");
            return;
        }
        const auto& value = found->second;
        lines.push_back(key + ": " + value.value + (closed_lifetime(entity.state) || value.stale ? " [stale]" : "") + (paused ? " [snapshot]" : ""));
        if (value.metadata_index) {
            lines.push_back("  Index " + to_string(*value.metadata_index) + " | serializer " + value.serializer +
                (value.serializer_id ? " (#" + to_string(*value.serializer_id) + ')' : "") + " | " + value.field_type);
        }
        lines.push_back("  " + value.packet_name + " @ sequence " + to_string(value.sequence) + " | " + elapsed(value.elapsed_us));
    };
    show("Health");
    if (entity.local_player) {
        show("Food");
        show("Food saturation");
    } else {
        lines.emplace_back("Food/saturation: unknown (local-player vitals only)");
    }
    bool equipment = false;
    bool effects = false;
    for (const auto& [key, value] : entity.observations) {
        if (key == "Health" || key == "Food" || key == "Food saturation") {
            continue;
        }
        equipment |= key.starts_with("Equipment:");
        effects |= key.starts_with("Effect:");
        show(key);
    }
    lines.push_back(equipment ? "Other equipment slots: unknown unless explicitly observed" : "Equipment: unknown (no slots observed)");
    if (!effects) {
        lines.emplace_back("Effects: unknown (no updates observed)");
    }
    for (const auto& [group, sequence] : entity.observation_gaps) {
        lines.push_back("Observation gap: " + group + " update unreadable @ sequence " + to_string(sequence));
    }
    if (entity.omitted_observations) {
        lines.push_back("Observation capacity reached: " + to_string(entity.omitted_observations) + " new-field updates omitted");
    }
    lines.emplace_back("Full component/NBT data: Timeline > Original packet (while retained).");
}

size_t shifted(size_t index, int offset, size_t count) {
    if (!count) {
        return 0;
    }
    return static_cast<size_t>(clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(count - 1)));
}

}

TuiEntities::TuiEntities(EntityWorkspaceAccess access) : access(move(access)) {
    if (!this->access.aliases_file.empty()) {
        const auto loaded = aliases.load(this->access.aliases_file);
        if (!loaded) {
            alias_error = loaded.error();
        }
    }
}

optional<string> TuiEntities::alias(const EntityRecord& entity) const {
    return server && entity.uuid ? aliases.find(*server, *entity.uuid) : std::nullopt;
}

void TuiEntities::clear_selection() {
    clear_packet();
    selected = 0;
    lifetime_index = 0;
    event_index = 0;
    detail_offset = 0;
    matching_lifetimes = 0;
    history_id.reset();
    history_generation = 0;
    entities = {};
    timeline = {};
    lifetimes.clear();
}

void TuiEntities::clear_packet() {
    inspector.close();
    packet.reset();
    packet_description.clear();
    packet_view = false;
}

bool TuiEntities::retain_packet() {
    const auto* event = selected_event();
    if (!session || !event) {
        message = "Select a retained entity event first.";
        return false;
    }
    if (packet && packet->sequence == event->sequence) {
        return true;
    }
    clear_packet();
    if (!access.packet) {
        message = "Raw packet lookup is unavailable for this session.";
        return false;
    }
    auto retained = access.packet(*session, event->sequence);
    if (!retained) {
        message = retained.error();
        return false;
    }
    if (retained->sequence != event->sequence || retained->injected || retained->context.state != ProtocolState::Play ||
        !is_supported_interception_protocol(retained->context.protocol_version) || retained->context.direction != event->direction ||
        retained->packet.identifier != event->packet_id) {
        message = "Retained packet does not match this entity event. Packet inspection cancelled.";
        return false;
    }
    if (retained->packet.payload.size() > MAXIMUM_ENTITY_INSPECTION_BYTES) {
        message = "Packet exceeds the 64 KiB inspection limit. Timeline metadata remains available.";
        return false;
    }
    packet = move(*retained);
    paused = true;
    message.clear();
    return true;
}

void TuiEntities::open_packet(bool bytes) {
    if (!retain_packet()) {
        return;
    }
    packet_view = true;
    detail_offset = 0;
    if (packet_description.empty()) {
        istringstream description(describe_packet(packet->packet, packet->context));
        for (string line; getline(description, line);) {
            packet_description.push_back(move(line));
        }
    }
    if (bytes) {
        inspector.open(*session, *packet, "entity event " + to_string(packet->sequence) + " original");
    } else {
        inspector.close();
    }
}

optional<PacketHistoryEntry> TuiEntities::packet_for_draft() {
    return retain_packet() ? packet : optional<PacketHistoryEntry>{};
}

void TuiEntities::report(string text) {
    message = move(text);
}

void TuiEntities::open(optional<uint64_t> next_session) {
    close();
    visible = true;
    session = next_session;
    server = session && access.server ? access.server(*session) : std::nullopt;
    reload();
}

void TuiEntities::refresh(optional<uint64_t> next_session) {
    if (!visible) {
        return;
    }
    const auto next_server = next_session && access.server ? access.server(*next_session) : std::nullopt;
    if (session != next_session || server != next_server) {
        clear_selection();
        cancel_input();
        session = next_session;
        server = next_server;
        paused = false;
        filter.clear();
        include_closed = false;
        message = next_session ? "Connection changed; entity selection cleared." : "Connection closed; entity snapshots cleared.";
    }
    if (!paused && !input_active()) {
        reload();
    }
}

void TuiEntities::close() {
    visible = false;
    paused = false;
    include_closed = false;
    session.reset();
    server.reset();
    clear_selection();
    cancel_input();
    filter.clear();
    message.clear();
}

optional<double> TuiEntities::distance(const EntityRecord& entity) const {
    const auto& player = entities.local_player;
    if (!entities.enabled || entities.session.empty() || entities.dimension.empty() || !entities.world_sequence || !player ||
        !player->local_player || player->protocol != entity.protocol || player->state != EntityState::Spawned || entity.state != EntityState::Spawned || player->world != entity.world ||
        !player->position || !entity.position || !player->position_issue.empty() || !entity.position_issue.empty() || !entities.orientation.issue.empty()) {
        return {};
    }
    const auto& origin = *player->position;
    const auto& target = *entity.position;
    const double value = std::hypot(target.x - origin.x, target.y - origin.y, target.z - origin.z);
    return std::isfinite(value) ? optional<double>{value} : std::nullopt;
}

void TuiEntities::sort_entities() {
    const auto* previous = selected_entity();
    const auto generation = previous ? previous->generation : 0;
    auto name = [this](const EntityRecord& entity) {
        string label = alias(entity).value_or(entity_label(entity));
        for (auto& character : label) {
            if (character >= 'A' && character <= 'Z') {
                character += 'a' - 'A';
            }
        }
        return label;
    };
    std::sort(entities.entries.begin(), entities.entries.end(), [&](const auto& left, const auto& right) {
        if (sort == Sort::Distance) {
            const auto before = distance(left);
            const auto after = distance(right);
            if (before.has_value() != after.has_value()) {
                return before.has_value();
            }
            if (!before && !after) {
                if (left.last_sequence != right.last_sequence) {
                    return left.last_sequence > right.last_sequence;
                }
                return left.id != right.id ? left.id > right.id : left.generation > right.generation;
            }
            if (before && *before != *after) {
                return descending ? *before > *after : *before < *after;
            }
        } else if (sort == Sort::Name) {
            const auto before = name(left);
            const auto after = name(right);
            if (before != after) {
                return descending ? before > after : before < after;
            }
        } else if (left.id != right.id) {
            return descending ? left.id > right.id : left.id < right.id;
        }
        return left.id != right.id ? left.id < right.id : left.generation > right.generation;
    });
    if (generation) {
        const auto found = std::ranges::find(entities.entries, generation, &EntityRecord::generation);
        if (found != entities.entries.end()) {
            selected = static_cast<size_t>(found - entities.entries.begin());
        }
    }
}

void TuiEntities::reload() {
    if (!session) {
        clear_selection();
        return;
    }
    if (history_id) {
        reload_history();
        return;
    }
    const auto* previous = selected_entity();
    const auto generation = previous ? previous->generation : 0;
    if (access.named_snapshot && server) {
        const auto named = aliases.matching_uuids(*server, filter);
        entities = access.named_snapshot(*session, filter, include_closed, named);
    } else {
        entities = access.snapshot ? access.snapshot(*session, filter, include_closed) : EntitySnapshot{};
    }
    selected = 0;
    sort_entities();
    selected = 0;
    if (generation) {
        const auto found = std::ranges::find(entities.entries, generation, &EntityRecord::generation);
        if (found != entities.entries.end()) {
            selected = static_cast<size_t>(found - entities.entries.begin());
        } else {
            message = entities.entries.empty() ? "Previous lifetime is outside these results; no entity selected." :
                "Previous lifetime is outside these results; selected #" + to_string(entities.entries.front().id) +
                    " (lifetime " + to_string(entities.entries.front().generation) + ").";
        }
    }
}

void TuiEntities::reload_history() {
    if (!session || !history_id || !access.history) {
        timeline = {};
        lifetimes.clear();
        return;
    }
    const auto* previous = selected_event();
    const auto sequence = previous ? previous->sequence : 0;
    auto all = access.history(*session, *history_id, 0);
    lifetimes = move(all.lifetimes);
    matching_lifetimes = all.matching_lifetimes;
    timeline = access.history(*session, *history_id, history_generation);
    if (std::ranges::find(lifetimes, history_generation, &EntityRecord::generation) == lifetimes.end() && !timeline.lifetimes.empty()) {
        lifetimes.push_back(timeline.lifetimes.front());
    }
    const auto lifetime = std::ranges::find(lifetimes, history_generation, &EntityRecord::generation);
    lifetime_index = lifetime == lifetimes.end() ? 0 : static_cast<size_t>(lifetime - lifetimes.begin());
    event_index = 0;
    if (sequence) {
        const auto event = std::ranges::find(timeline.entries, sequence, &EntityHistoryEntry::sequence);
        if (event != timeline.entries.end()) {
            event_index = static_cast<size_t>(event - timeline.entries.begin());
        } else {
            message = "Selected event is no longer retained; showing the newest retained event.";
        }
    }
}

void TuiEntities::open_history() {
    const auto* entity = selected_entity();
    if (!entity) {
        message = "Select a retained entity lifetime first.";
        return;
    }
    history_id = entity->id;
    history_generation = entity->generation;
    event_index = 0;
    detail_offset = 0;
    reload_history();
    paused = true;
    message = "Timeline snapshot paused.";
}

void TuiEntities::change_lifetime(int offset) {
    if (!history_id || lifetimes.empty()) {
        return;
    }
    const auto next = shifted(lifetime_index, offset, lifetimes.size());
    if (next == lifetime_index) {
        return;
    }
    lifetime_index = next;
    history_generation = lifetimes[lifetime_index].generation;
    clear_packet();
    event_index = 0;
    detail_offset = 0;
    timeline = {};
    reload_history();
    paused = true;
    message.clear();
}

const EntityRecord* TuiEntities::selected_entity() const {
    if (history_id) {
        return timeline.lifetimes.empty() ? nullptr : &timeline.lifetimes.front();
    }
    return selected < entities.entries.size() ? &entities.entries[selected] : nullptr;
}

const EntityHistoryEntry* TuiEntities::selected_event() const {
    return history_id && event_index < timeline.entries.size() ? &timeline.entries[event_index] : nullptr;
}

void TuiEntities::navigate(int offset) {
    if (input_active()) {
        return;
    }
    if (inspector.visible) {
        inspector.key(offset < 0 ? 'k' : 'j');
        return;
    }
    if (packet_view) {
        detail_offset = shifted(detail_offset, offset, MAXIMUM_ENTITY_DETAIL_LINES);
        return;
    }
    clear_packet();
    if (history_id) {
        event_index = shifted(event_index, offset, timeline.entries.size());
    } else {
        selected = shifted(selected, offset, entities.entries.size());
    }
    detail_offset = 0;
    if (history_id) {
        paused = true;
    }
    message.clear();
}

bool TuiEntities::input_active() const {
    return editing_filter || editing_alias;
}

void TuiEntities::cancel_input() {
    editing_filter = false;
    editing_alias = false;
    input_overflow = false;
    text_input.reset();
    input.clear();
}

void TuiEntities::paste_character(unsigned char value) {
    if (!input_active()) {
        return;
    }
    text_input.append(input, value, editing_alias ? MAXIMUM_ENTITY_ALIAS_BYTES : MAXIMUM_ENTITY_FILTER_CHARACTERS);
    if (text_input.failed()) {
        input_overflow = true;
        message = text_input.error();
    }
}

void TuiEntities::escape(string_view sequence) {
    if (input_active()) {
        return;
    }
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    if (packet_view && (sequence == "\x1b[D" || sequence == "\x1bOD" || sequence == "\x1b[C" || sequence == "\x1bOC")) {
        return;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    } else if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[D" || sequence == "\x1bOD") {
        change_lifetime(-1);
    } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
        change_lifetime(1);
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        navigate(-TERMINAL_LIST_BOUNDARY_STEP);
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        navigate(TERMINAL_LIST_BOUNDARY_STEP);
    }
}

void TuiEntities::filter_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (input_overflow || !text_input.ready()) {
            message = text_input.error();
            return;
        }
        filter = input;
        cancel_input();
        if (history_id) {
            clear_selection();
        }
        reload();
        paused = true;
        message.clear();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        input_overflow = false;
        text_input.reset();
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(input);
    } else {
        paste_character(value);
    }
}

void TuiEntities::edit_alias() {
    const auto* entity = selected_entity();
    if (!entity || !entity->uuid || !server || !entity_alias_server_key(*server)) {
        message = "Select an entity with an observed UUID and known upstream server first.";
        return;
    }
    if (!alias_error.empty() || access.aliases_file.empty()) {
        message = alias_error.empty() ? "Entity alias storage is unavailable." : alias_error;
        return;
    }
    editing_alias = true;
    paused = true;
    input = alias(*entity).value_or("");
    input_overflow = false;
    text_input.reset();
    message = "Local alias for this server and UUID. Leave empty to remove.";
}

void TuiEntities::alias_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (input_overflow || !text_input.ready()) {
            message = text_input.error();
            return;
        }
        const auto* entity = selected_entity();
        const auto current_server = session && access.server ? access.server(*session) : std::nullopt;
        if (!entity || !entity->uuid || !server || current_server != server) {
            cancel_input();
            message = "Entity alias cancelled because its session or server changed.";
            return;
        }
        const auto saved = aliases.set(*server, *entity->uuid, input);
        if (!saved) {
            message = saved.error();
            return;
        }
        const bool removed = !alias(*entity);
        cancel_input();
        if (!history_id && sort == Sort::Name) {
            sort_entities();
        }
        message = removed ? "Local alias removed; observed identity is unchanged." : "Local alias saved for this server + UUID; restored when observed again.";
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        input_overflow = false;
        text_input.reset();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(input);
    } else {
        paste_character(value);
    }
}

void TuiEntities::packet_key(unsigned char value) {
    if (value == 'b') {
        clear_packet();
        detail_offset = 0;
        message.clear();
    } else if (value == 'u') {
        open_packet(true);
    } else if (value == 'j' || value == 'k') {
        navigate(value == 'j' ? 1 : -1);
    } else if (value == '{' || value == '}') {
        detail_offset = shifted(detail_offset, value == '{' ? -5 : 5, MAXIMUM_ENTITY_DETAIL_LINES);
    }
}

bool TuiEntities::go_back() {
    if (!inspector.visible && !packet_view && !history_id) {
        return false;
    }
    key('b');
    return true;
}

void TuiEntities::key(unsigned char value) {
    if (editing_alias) {
        alias_key(value);
        return;
    }
    if (editing_filter) {
        filter_key(value);
        return;
    }
    if (inspector.visible) {
        if (value == 'u' || value == 'b') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return;
    }
    if (packet_view) {
        packet_key(value);
        return;
    }
    if (!history_id && (value == 'i' || value == 't' || value == 'd' || value == 'v')) {
        if (value == 'v') {
            descending = !descending;
        } else {
            const auto next = value == 'i' ? Sort::Id : value == 't' ? Sort::Name : Sort::Distance;
            if (sort != next) {
                descending = false;
            }
            sort = next;
        }
        sort_entities();
        detail_offset = 0;
        message.clear();
        return;
    }
    if (value == 'r') {
        edit_alias();
        return;
    }
    if (value == 'm') {
        if (selected_entity() || selected_event()) {
            technical_details = !technical_details;
            detail_offset = 0;
        }
        return;
    }
    if (value == 'j') {
        navigate(1);
    } else if (value == 'k') {
        navigate(-1);
    } else if (value == '[') {
        change_lifetime(-1);
    } else if (value == ']') {
        change_lifetime(1);
    } else if (value == '{' || value == '}') {
        detail_offset = shifted(detail_offset, value == '{' ? -5 : 5, MAXIMUM_ENTITY_DETAIL_LINES);
        paused = true;
    } else if (value == '\r' || value == '\n') {
        if (!history_id) {
            open_history();
        } else {
            open_packet(false);
        }
    } else if (value == 'u' && history_id) {
        open_packet(true);
    } else if (value == 'b' && history_id) {
        history_id.reset();
        timeline = {};
        lifetimes.clear();
        detail_offset = 0;
        reload();
        message.clear();
    } else if (value == ' ') {
        paused = !paused;
        if (!paused) {
            message.clear();
            reload();
        }
    } else if (value == '/') {
        editing_filter = true;
        input = filter;
        input_overflow = false;
        text_input.reset();
        paused = true;
        message.clear();
    } else if (value == 'a') {
        include_closed = !include_closed;
        reload();
        paused = true;
        message.clear();
    } else if (value == 'x') {
        filter.clear();
        include_closed = false;
        if (history_id) {
            clear_selection();
        }
        reload();
        paused = true;
        message.clear();
    }
}

vector<string> TuiEntities::details() const {
    vector<string> lines;
    if (packet_view && packet) {
        const auto* event = selected_event();
        lines.push_back("Original received packet | sequence " + to_string(packet->sequence));
        lines.push_back(string(packet->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | protocol " +
            to_string(packet->context.protocol_version) + " | " + packet_id(packet->packet.identifier) + " | " + to_string(packet->packet.payload.size()) +
            " payload bytes");
        if (event) {
            lines.push_back("Entity " + to_string(event->id) + " | lifetime " + to_string(event->generation) + " | world " + to_string(event->world));
            lines.push_back("Name at event: " + event->name.value_or("unknown"));
            lines.push_back("UUID at event: " + event->uuid.value_or("unknown"));
            lines.push_back("Type at event: " + event->type_name.value_or("unknown"));
            position_lines(lines, event->position, event->position_issue, event->state, true);
        }
        lines.emplace_back("Pinned original snapshot; automatic transform results are not shown here.");
        lines.emplace_back("");
        lines.insert(lines.end(), packet_description.begin(), packet_description.end());
        return lines;
    }
    const auto* entity = selected_entity();
    if (history_id && !technical_details) {
        if (const auto* event = selected_event()) {
            lines.push_back(event_label(*event) + " | sequence " + to_string(event->sequence) + " | " + elapsed(event->elapsed_us));
            lines.push_back("Entity " + to_string(event->id) + " | lifetime " + to_string(event->generation) + " | " + string(entity_state_name(event->state)));
            lines.push_back("Name at event: " + event->name.value_or("not observed"));
            lines.push_back("Type at event: " + event->type_name.value_or("not observed"));
            lines.push_back(event_summary(*event));
            if (event->action != "position" && event->action != "first_position" && event->action != "spawn" && event->position) {
                lines.push_back("XYZ at event: " + compact_position(*event->position) + (!event->position_issue.empty() ? " [stale]" : ""));
            }
            lines.emplace_back("");
            lines.push_back(string(event->direction == PacketDirection::ClientToServer ? "Client to server: " : "Server to client: ") + event->packet_name);
            if (event->action == "partial_reference") {
                lines.emplace_back("Entity ID validated; packet body remains undecoded.");
            }
            if (!entity) {
                lines.emplace_back("Lifetime metadata was evicted; this event retains its observed identity.");
            }
        } else {
            lines.emplace_back("No retained packet events for this lifetime.");
        }
        return lines;
    }
    if (entity && !history_id) {
        lines.push_back("Type: " + entity_type_label(*entity) + (entity->type_id ? " (#" + to_string(*entity->type_id) + ')' : ""));
        if (!access.aliases_file.empty()) {
            const auto label = alias(*entity);
            lines.push_back("Local alias: " + label.value_or("none") + " | r rename / clear");
            if (server && technical_details) {
                lines.push_back("Alias scope: " + entity_alias_server_key(*server).value_or("unknown") + " + observed UUID");
            }
        }
        lines.push_back("Entity ID: " + to_string(entity->id) + " | lifetime " + to_string(entity->generation));
        lines.push_back("State: " + string(entity_state_name(entity->state)) + (entity->local_player ? " | local player" : ""));
        if (technical_details) {
            lines.push_back("World epoch: " + to_string(entity->world));
        }
        if (entity->name || technical_details) {
            lines.push_back("Name: " + entity->name.value_or("Not observed"));
        }
        const auto release = session && access.reference_release ? access.reference_release(*session) : std::string{};
        if (const auto geometry = release.empty() ? std::nullopt : observed_entity_geometry(*entity, release)) {
            ostringstream dimensions;
            dimensions << "Bounds: " << geometry->width << " × " << geometry->height << " blocks";
            lines.push_back(dimensions.str());
            if (technical_details) {
                lines.push_back(geometry->evidence);
            }
        }
        if (!technical_details) {
            if (entity->type_name && is_dropped_item_type(entity->protocol, *entity->type_name) && !entity->observations.contains("Metadata: item")) {
                lines.emplace_back("Dropped item: not observed");
            }
            if (entity->position) {
                const bool stale = closed_lifetime(entity->state) || !entity->position_issue.empty();
                lines.push_back("XYZ: " + compact_position(*entity->position) + (stale ? " [stale]" : "") + (paused ? " [snapshot]" : ""));
            } else {
                lines.push_back("Position: not observed");
            }
            if (!entity->position_issue.empty()) {
                lines.push_back("Position evidence gap: " + entity->position_issue);
            }
            const auto range = distance(*entity);
            ostringstream location;
            location << "Distance: ";
            if (range) {
                location << std::fixed << std::setprecision(1) << *range << " blocks" << (paused ? " [snapshot]" : " [observed]");
            } else {
                location << "unavailable";
            }
            lines.push_back(location.str());
            const bool current_world = entity->state == EntityState::Spawned || entity->state == EntityState::ReferenceOnly ||
                (entities.local_player && entities.local_player->world == entity->world);
            lines.push_back("Dimension: " + (!current_world || entities.dimension.empty() ? string("not observed for this lifetime") : entities.dimension));
            overview_observations(lines, *entity, paused);
            if (!entity->observation_gaps.empty() || entity->omitted_observations) {
                lines.push_back("Observed state: partial coverage");
            }
            if (entity->state == EntityState::ReferenceOnly) {
                lines.emplace_back("No spawn observed; identity may be unknown.");
            }
            return lines;
        }
        position_lines(lines, entity->position, entity->position_issue, entity->state, paused);
        lines.push_back("UUID: " + entity->uuid.value_or("unknown"));
        lines.push_back("First sequence: " + to_string(entity->first_sequence) + " | last: " + to_string(entity->last_sequence));
        if (entity->name) {
            lines.push_back("Name evidence: " + entity->name_source + " @ sequence " + to_string(entity->name_sequence));
        }
        if (!entity->type_source.empty()) {
            lines.push_back(
                "Type evidence: " + entity->type_source + " @ sequence " + to_string(entity->type_sequence) + " | protocol " + to_string(entity->protocol));
        }
        observation_lines(lines, *entity, paused);
        if (entity->state == EntityState::ReferenceOnly) {
            lines.push_back("No spawn observed; identity may be unknown.");
        }
    } else if (history_id && !entity) {
        lines.push_back("Lifetime metadata was evicted; remaining events retain their identity at observation time.");
    } else if (!history_id) {
        lines.push_back("No retained lifetimes match. / filters type, name, UUID or exact ID; a includes closed lifetimes.");
    }
    if (const auto* event = selected_event()) {
        lines.emplace_back("");
        lines.push_back("Sequence: " + to_string(event->sequence) + " | " + elapsed(event->elapsed_us));
        lines.push_back(
            string(event->direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + packet_id(event->packet_id) + " " + event->packet_name);
        lines.push_back("Action: " + event->action + " | lifetime " + to_string(event->generation) + " | world " + to_string(event->world));
        lines.push_back("Name at event: " + event->name.value_or("unknown"));
        lines.push_back("UUID at event: " + event->uuid.value_or("unknown"));
        lines.push_back("Type at event: " + event->type_name.value_or("unknown"));
        position_lines(lines, event->position, event->position_issue, event->state, true);
        if (!event->detail.empty()) {
            lines.push_back("Observed fields: " + event->detail);
        }
        if (event->action == "partial_reference") {
            lines.push_back("Validated entity-ID prefix only; packet body remains undecoded.");
        }
    } else if (history_id) {
        lines.push_back("No retained packet events for this lifetime.");
    }
    return lines;
}

void TuiEntities::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }
    detail_offset = offset;
}

bool TuiEntities::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.select_at(page, areas, x, y, extend);
}

bool TuiEntities::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiEntities::cancel_byte_drag() {
    inspector.cancel_drag();
}

TuiPage TuiEntities::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    if (inspector.visible) {
        auto page = inspector.render(rows, columns, byte_pane, toolbar);
        page.shortcuts = {"u/b packet details | n create draft | Esc packets | Read-only original"};
        page.actions.push_back({"n Draft", 'n'});
        if (!message.empty()) {
            if (packet_view) {
                page.primary = page.secondary;
                page.secondary = {};
            }
            page.message = message;
        }
        return page;
    }
    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused;
    page.stacked = columns < 110;
    page.title = string(packet_view ? "Entities | original packet" : "Entities") + (!session ? " | choose a Minecraft connection" : paused ? " | paused snapshot" : " | live");
    const bool enabled = history_id ? timeline.enabled : entities.enabled;
    const auto& stats = history_id ? timeline.stats : entities.stats;
    if (history_id) {
        page.status.push_back("ID " + to_string(*history_id) + " | lifetime " + to_string(history_generation) + " | " + to_string(lifetimes.size()) + "/" +
            to_string(matching_lifetimes) + " lifetimes | " + to_string(timeline.entries.size()) + "/" + to_string(timeline.matching_events) + " events");
    } else {
        page.status.push_back(string(include_closed ? "All retained lifetimes" : "Open lifetimes") + " | " + to_string(entities.entries.size()) + "/" +
            to_string(entities.matches) + " matches | filter: " + (filter.empty() ? "any" : filter));
    }
    if (!history_id && entities.matches > entities.entries.size()) {
        page.status.back() += " | sorting shown subset";
    }
    page.primary.title = history_id ? "Entity events" : "Entity lifetimes";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = history_id ? event_index : selected;
    page.primary.list_generation = session.value_or(0);
    page.primary_columns = min(columns * 55 / 100, size_t{90});
    const bool show_xyz = (page.stacked ? columns : page.primary_columns) >= 88;
    if (history_id) {
        page.primary.heading = "SEQUENCE  EVENT / OBSERVED VALUE";
        for (const auto& event : timeline.entries) {
            page.primary.lines.push_back(to_string(event.sequence) + " " + event_label(event) + " | " + event_summary(event));
            page.primary.styles.push_back({{0, to_string(event.sequence).size(), TuiTone::Muted},
                {to_string(event.sequence).size() + 1, event_label(event).size(), event.action == "remove" ? TuiTone::Modified : TuiTone::Accent}});
        }
    } else {
        page.primary.heading = "ID          ENTITY                    DIST" + string(show_xyz ? "     XYZ" : "");
        for (const auto& entity : entities.entries) {
            const auto label = alias(entity);
            const string identity = terminal_text((label ? *label + " [local] | " : "") + entity_label(entity), 25);
            ostringstream prefix;
            prefix << std::left << std::setw(12) << entity.id;
            string row = prefix.str() + identity + string(26 - static_cast<size_t>(ftxui::string_width(identity)), ' ');
            const auto range = distance(entity);
            ostringstream range_text;
            if (range) {
                range_text << std::fixed << std::setprecision(1) << *range;
            } else {
                range_text << "--";
            }
            row += range_text.str();
            if (show_xyz && entity.position) {
                row += string(range_text.str().size() < 12 ? 12 - range_text.str().size() : 1, ' ');
                ostringstream position;
                position << std::fixed << std::setprecision(2) << entity.position->x << ", " << entity.position->y << ", " << entity.position->z;
                row += position.str();
            } else if (show_xyz) {
                row += "  Not observed";
            }
            if (entity.state != EntityState::Spawned) {
                row += " [" + string(entity_state_name(entity.state)) + ']';
            }
            if (entity.local_player) {
                row += " [you]";
            }
            if (closed_lifetime(entity.state) || !entity.position_issue.empty()) {
                row += entity.position ? " [stale]" : " [position unknown]";
            }
            page.primary.row_keys.push_back(to_string(entity.generation));
            page.primary.lines.push_back(move(row));
            page.primary.styles.push_back({{12, identity.size(), TuiTone::Value},
                {12 + identity.size(), page.primary.lines.back().size() - 12 - identity.size(), TuiTone::Field}});
        }
    }
    const bool selection = !page.primary.lines.empty();
    if (!selection) {
        page.primary.selectable = false;
        string empty = "No entities observed yet.";
        if (!session) {
            empty = "No Minecraft connection selected.";
        } else if (!enabled) {
            empty = "Entity tracking unavailable.";
        } else if (history_id) {
            empty = "No retained entity events; older events may have expired.";
        } else if (!filter.empty()) {
            empty = "No matching lifetimes. Change or clear the filter.";
        } else if (!include_closed && entities.stats.entities > 0) {
            empty = "No open lifetimes. Include closed to inspect history.";
        } else if (entities.stats.evicted_entities > 0) {
            empty = "No retained lifetimes; earlier entity data expired.";
        }
        page.primary.lines = {move(empty)};
    }
    page.secondary.title = packet_view ? "Original packet" : technical_details ? "Technical details" : history_id ? "Event at observation" : "Entity overview";
    page.secondary.offset = detail_offset;
    if (enabled) {
        page.secondary.lines = details();
    } else if (session) {
        page.secondary.lines = {"Entity tracking unavailable for this session."};
    } else {
        page.secondary.lines = {"No Minecraft connection selected. Entity snapshots were cleared."};
    }
    for (const auto& line : page.secondary.lines) {
        const auto separator = line.find(": ");
        page.secondary.styles.push_back(separator == string::npos ? vector<TuiStyledRange>{} : vector<TuiStyledRange>{{0, separator, TuiTone::Muted}});
    }
    if (technical_details) {
        page.secondary.lines.push_back("Skipped packets: " + to_string(stats.skipped_packets) + " | partial ID references: " + to_string(stats.partial_references) +
            " | profiles evicted: " + to_string(stats.evicted_profiles));
        page.secondary.lines.push_back("Retained: " + to_string(stats.entities) + " lifetimes, " + to_string(stats.history) +
            " events | evicted: " + to_string(stats.evicted_entities) + '/' + to_string(stats.evicted_history));
    }
    page.message = message;
    if (message.empty() && !alias_error.empty()) {
        page.message = alias_error;
    }
    page.shortcuts = {"Arrows select | { } details | Esc back"};
    page.actions = {{"Enter Timeline", '\r', selection, false, false, true}, {"/ Filter", '/'}, {include_closed ? "a Open lifetimes" : "a Include closed", 'a'},
        {"x Clear filter", 'x'}, {paused ? "Space Resume live" : "Space Pause view", ' '}};
    if (packet_view) {
        page.actions = {{"u Bytes", 'u'}, {"n Draft", 'n'}, {"b Timeline", 'b'}};
    } else if (history_id) {
        page.actions = {{"Enter Original packet", '\r', selection, false, false, true}, {"u Inspect bytes", 'u', selection}, {"n Create draft", 'n', selection},
            {"[ Previous lifetime", '[', lifetime_index > 0}, {"] Next lifetime", ']', lifetime_index + 1 < lifetimes.size()}, {"b Entity list", 'b'}};
    }
    if (!packet_view) {
        page.actions.push_back({technical_details ? "m Overview" : "m Technical details", 'm', selected_entity() != nullptr || selected_event() != nullptr});
        const auto* entity = selected_entity();
        page.actions.push_back({"r Name / save alias", 'r', entity && entity->uuid && server && entity_alias_server_key(*server) && !access.aliases_file.empty() && alias_error.empty()});
    }
    if (!history_id && !packet_view && !input_active()) {
        page.sections = {{"i ID", 'i', true, sort == Sort::Id}, {"t Name/type", 't', true, sort == Sort::Name},
            {"d Distance", 'd', true, sort == Sort::Distance}, {descending ? "v Descending" : "v Ascending", 'v'}};
    }
    if (editing_alias) {
        const string label = "Local alias (Enter save, empty clears, Ctrl+U clear, Esc cancel): ";
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{"Enter Save alias", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    if (editing_filter) {
        const string label = "Filter (Enter apply, Ctrl+U clear, Esc cancel): ";
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    return page;
}

}
