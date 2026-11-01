// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiEntities.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/components/TuiLayout.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <iomanip>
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
    return entity_type_label(entity);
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
    if (state == EntityState::Removed || state == EntityState::Superseded || state == EntityState::WorldReset || state == EntityState::EvidenceGap) {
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
        const bool closed = entity.state == EntityState::Removed || entity.state == EntityState::Superseded || entity.state == EntityState::WorldReset ||
            entity.state == EntityState::EvidenceGap;
        lines.push_back(key + ": " + value.value + (closed || value.stale ? " [stale]" : "") + (paused ? " [snapshot]" : ""));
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
    lines.emplace_back("Item summaries omit component/NBT contents; u inspects a selected event.");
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
        message = "Retained packet does not match this entity event. Nothing opened or sent.";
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
    entities = access.snapshot ? access.snapshot(*session, filter, include_closed) : EntitySnapshot{};
    selected = 0;
    if (generation) {
        const auto found = std::ranges::find(entities.entries, generation, &EntityRecord::generation);
        if (found != entities.entries.end()) {
            selected = static_cast<size_t>(found - entities.entries.begin());
        } else {
            message = "Selected lifetime is no longer in this list; use all or an ID filter.";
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
    message = "Timeline snapshot paused. Space resumes updates; [ ] changes lifetime.";
}

void TuiEntities::change_lifetime(int offset) {
    if (!history_id || lifetimes.empty()) {
        return;
    }
    lifetime_index = shifted(lifetime_index, offset, lifetimes.size());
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
    paused = true;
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
        clear_selection();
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
    message = "Local label for this server + UUID; empty removes it. Server data is unchanged.";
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
    if (value == 'r') {
        edit_alias();
        return;
    }
    if (value == 'm') {
        observations_view = !observations_view;
        detail_offset = 0;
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
        clear_selection();
        reload();
        paused = true;
        message.clear();
    } else if (value == 'x') {
        filter.clear();
        include_closed = false;
        clear_selection();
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
    if (entity) {
        if (!access.aliases_file.empty()) {
            const auto label = alias(*entity);
            lines.push_back("Local alias: " + label.value_or("none") + " | r rename / clear");
            if (server) {
                lines.push_back("Alias scope: " + entity_alias_server_key(*server).value_or("unknown") + " + observed UUID");
            }
        }
        if (observations_view) {
            lines.push_back("Entity ID: " + to_string(entity->id) + " | " + entity_label(*entity));
            observation_lines(lines, *entity, paused);
            return lines;
        }
        lines.push_back("Entity ID: " + to_string(entity->id) + " | lifetime " + to_string(entity->generation));
        lines.push_back(
            "World: " + to_string(entity->world) + " | " + string(entity_state_name(entity->state)) + (entity->local_player ? " | local player" : ""));
        lines.push_back("Name: " + entity->name.value_or("Not observed"));
        lines.push_back("Type: " + entity_type_label(*entity) + (entity->type_id ? " (#" + to_string(*entity->type_id) + ')' : ""));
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
        if (entity->state == EntityState::ReferenceOnly) {
            lines.push_back("No spawn observed; identity may be unknown.");
        }
    } else if (history_id) {
        lines.push_back("Lifetime metadata was evicted; remaining events retain their identity at observation time.");
    } else {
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

TuiPage TuiEntities::render(size_t rows, size_t columns) {
    if (inspector.visible) {
        auto page = inspector.render(rows, columns);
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
    page.stacked = columns < 110;
    page.title = string(packet_view ? "Entities | original packet" : "Entities") + (paused ? " | paused snapshot" : " | live");
    const bool enabled = history_id ? timeline.enabled : entities.enabled;
    const auto& stats = history_id ? timeline.stats : entities.stats;
    if (history_id) {
        page.status.push_back("ID " + to_string(*history_id) + " | lifetime " + to_string(history_generation) + " | " + to_string(lifetimes.size()) + "/" +
            to_string(matching_lifetimes) + " lifetimes | " + to_string(timeline.entries.size()) + "/" + to_string(timeline.matching_events) + " events");
    } else {
        page.status.push_back(string(include_closed ? "All retained lifetimes" : "Open lifetimes") + " | " + to_string(entities.entries.size()) + "/" +
            to_string(entities.matches) + " matches | filter: " + (filter.empty() ? "any" : filter));
    }
    page.primary.title = history_id ? "Entity events" : "Entity lifetimes";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = history_id ? event_index : selected;
    page.primary_columns = min(columns * 55 / 100, size_t{90});
    if (history_id) {
        for (const auto& event : timeline.entries) {
            page.primary.lines.push_back(
                to_string(event.sequence) + (event.direction == PacketDirection::ClientToServer ? " c2s " : " s2c ") + event.packet_name);
        }
    } else {
        page.primary.heading = "ID          ENTITY                    XYZ (~)";
        for (const auto& entity : entities.entries) {
            const auto label = alias(entity);
            const string identity = terminal_text((label ? *label + " [local] | " : "") + entity_label(entity), 25);
            ostringstream prefix;
            prefix << std::left << std::setw(12) << entity.id;
            string row = prefix.str() + identity + string(26 - static_cast<size_t>(ftxui::string_width(identity)), ' ');
            if (entity.position) {
                ostringstream position;
                position << std::fixed << std::setprecision(2) << entity.position->x << ", " << entity.position->y << ", " << entity.position->z;
                row += position.str();
            } else {
                row += "Not observed";
            }
            if (entity.state != EntityState::Spawned) {
                row += " [" + string(entity_state_name(entity.state)) + ']';
            }
            if (entity.state == EntityState::Removed || entity.state == EntityState::Superseded || entity.state == EntityState::WorldReset ||
                entity.state == EntityState::EvidenceGap || !entity.position_issue.empty()) {
                row += entity.position ? " [stale]" : " [position unknown]";
            }
            page.primary.lines.push_back(move(row));
            page.primary.styles.push_back({{12, identity.size(), TuiTone::Value},
                {12 + identity.size(), page.primary.lines.back().size() - 12 - identity.size(), TuiTone::Field}});
        }
    }
    const bool selection = !page.primary.lines.empty();
    if (!selection) {
        page.primary.selectable = false;
        page.primary.lines = {history_id ? "No retained entity events." : "No matching entity lifetimes."};
    }
    page.secondary.title = packet_view ? "Original packet" : (observations_view ? "Observed state" : "Observed details");
    page.secondary.offset = detail_offset;
    if (enabled) {
        page.secondary.lines = details();
    } else if (session) {
        page.secondary.lines = {"Entity tracking unavailable for this session."};
    } else {
        page.secondary.lines = {"No active connection. Entity snapshots were cleared."};
    }
    for (const auto& line : page.secondary.lines) {
        const auto separator = line.find(": ");
        page.secondary.styles.push_back(separator == string::npos ? vector<TuiStyledRange>{} : vector<TuiStyledRange>{{0, separator, TuiTone::Muted}});
    }
    page.secondary.lines.push_back("Skipped packets: " + to_string(stats.skipped_packets) + " | partial ID references: " + to_string(stats.partial_references) +
        " | profiles evicted: " + to_string(stats.evicted_profiles));
    page.message = message;
    if (message.empty() && !alias_error.empty()) {
        page.message = alias_error;
    }
    page.secondary.lines.push_back("Retained: " + to_string(stats.entities) + " lifetimes, " + to_string(stats.history) +
        " events | evicted: " + to_string(stats.evicted_entities) + '/' + to_string(stats.evicted_history));
    page.shortcuts = {"Arrows select | { } details | Esc back"};
    page.actions = {{"Enter Timeline", '\r', selection}, {"/ Filter", '/'}, {include_closed ? "a Open lifetimes" : "a Include closed", 'a'},
        {"x Clear filter", 'x'}, {paused ? "Space Resume live" : "Space Pause view", ' '}};
    if (packet_view) {
        page.actions = {{"u Bytes", 'u'}, {"n Draft", 'n'}, {"b Timeline", 'b'}};
    } else if (history_id) {
        page.actions = {{"Enter Original packet", '\r', selection}, {"u Inspect bytes", 'u', selection}, {"n Create draft", 'n', selection},
            {"[ Previous lifetime", '['}, {"] Next lifetime", ']'}, {"b Entity list", 'b'}};
    }
    if (!packet_view) {
        page.actions.push_back({observations_view ? "m Identity / XYZ" : "m Observed state", 'm', selected_entity() != nullptr});
        const auto* entity = selected_entity();
        page.actions.push_back({"r Name / save alias", 'r', entity && entity->uuid && server && entity_alias_server_key(*server) && !access.aliases_file.empty() && alias_error.empty()});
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
