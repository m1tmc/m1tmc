#include "ui/TuiEntities.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::int32_t;
using std::istringstream;
using std::getline;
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
constexpr size_t MAXIMUM_ENTITY_DETAIL_LINE_CHARACTERS = 8192;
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

size_t shifted(size_t index, int offset, size_t count) {
    if (!count) {
        return 0;
    }
    return static_cast<size_t>(clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(count - 1)));
}

}

TuiEntities::TuiEntities(EntityWorkspaceAccess access) : access(move(access)) {}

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
    if (retained->sequence != event->sequence || retained->injected || retained->context.state != ProtocolState::Play || !is_supported_interception_protocol(retained->context.protocol_version) || retained->context.direction != event->direction || retained->packet.identifier != event->packet_id) {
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
    reload();
}

void TuiEntities::refresh(optional<uint64_t> next_session) {
    if (!visible) {
        return;
    }
    if (session != next_session) {
        clear_selection();
        cancel_input();
        session = next_session;
        paused = false;
        filter.clear();
        include_closed = false;
        message = next_session ? "Session changed; entity selection cleared." : "Session closed; entity snapshots cleared.";
    }
    if (!paused && !editing_filter) {
        reload();
    }
}

void TuiEntities::close() {
    visible = false;
    paused = false;
    include_closed = false;
    session.reset();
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
    if (editing_filter) {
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
    return editing_filter;
}

void TuiEntities::cancel_input() {
    editing_filter = false;
    input_overflow = false;
    input.clear();
}

void TuiEntities::paste_character(unsigned char value) {
    if (!editing_filter || value < ' ' || value > '~') {
        return;
    }
    if (input.size() == MAXIMUM_ENTITY_FILTER_CHARACTERS || input_overflow) {
        input_overflow = true;
        message = "Filter exceeds 128 characters; Ctrl+U clears or Esc cancels.";
        return;
    }
    input.push_back(static_cast<char>(value));
}

void TuiEntities::escape(string_view sequence) {
    if (editing_filter) {
        return;
    }
    if (inspector.visible) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            inspector.key('k');
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            inspector.key('j');
        } else if (sequence == "\x1b[D" || sequence == "\x1bOD") {
            inspector.key('h');
        } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
            inspector.key('l');
        } else if (sequence == "\x1b[5~") {
            inspector.key('[');
        } else if (sequence == "\x1b[6~") {
            inspector.key(']');
        } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
            inspector.key('0');
        } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
            inspector.key('$');
        }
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
        if (input_overflow) {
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
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (!input.empty()) {
            input.pop_back();
        }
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
        lines.push_back(string(packet->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | protocol " + to_string(packet->context.protocol_version) + " | " + packet_id(packet->packet.identifier) + " | " + to_string(packet->packet.payload.size()) + " payload bytes");
        if (event) {
            lines.push_back("Entity " + to_string(event->id) + " | lifetime " + to_string(event->generation) + " | world " + to_string(event->world));
            lines.push_back("Name at event: " + event->name.value_or("unknown"));
            lines.push_back("UUID at event: " + event->uuid.value_or("unknown"));
        }
        lines.emplace_back("Pinned original snapshot; automatic transform results are not shown here.");
        lines.emplace_back("");
        lines.insert(lines.end(), packet_description.begin(), packet_description.end());
        return lines;
    }
    const auto* entity = selected_entity();
    if (entity) {
        lines.push_back("Entity ID: " + to_string(entity->id) + " | lifetime " + to_string(entity->generation));
        lines.push_back("World: " + to_string(entity->world) + " | " + string(entity_state_name(entity->state)) + (entity->local_player ? " | local player" : ""));
        lines.push_back("Name: " + entity->name.value_or("unknown"));
        lines.push_back("UUID: " + entity->uuid.value_or("unknown"));
        lines.push_back("Type: " + (entity->type_id ? "#" + to_string(*entity->type_id) : "unknown"));
        lines.push_back("First sequence: " + to_string(entity->first_sequence) + " | last: " + to_string(entity->last_sequence));
        if (entity->name) {
            lines.push_back("Name evidence: " + entity->name_source + " @ sequence " + to_string(entity->name_sequence));
        }
        if (entity->state == EntityState::ReferenceOnly) {
            lines.push_back("No spawn observed; identity may be unknown.");
        }
    } else if (history_id) {
        lines.push_back("Lifetime metadata was evicted; remaining events retain their identity at observation time.");
    } else {
        lines.push_back("No retained lifetimes match. / filters name, UUID or exact ID; a includes closed lifetimes.");
    }
    if (const auto* event = selected_event()) {
        lines.emplace_back("");
        lines.push_back("Sequence: " + to_string(event->sequence) + " | " + elapsed(event->elapsed_us));
        lines.push_back(string(event->direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + packet_id(event->packet_id) + " " + event->packet_name);
        lines.push_back("Action: " + event->action + " | lifetime " + to_string(event->generation) + " | world " + to_string(event->world));
        lines.push_back("Name at event: " + event->name.value_or("unknown"));
        lines.push_back("UUID at event: " + event->uuid.value_or("unknown"));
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

vector<string> TuiEntities::render(vector<string> screen, size_t columns) {
    if (screen.size() < MINIMUM_TERMINAL_ROWS || columns < MINIMUM_TERMINAL_COLUMNS) {
        return {"Entity browser requires at least 80 columns and 24 rows."};
    }
    if (inspector.visible) {
        screen = inspector.render(move(screen), columns);
        screen.back() = "u/b: packet details | n: create draft | Esc packets | Read-only original | q quit";
        if (!message.empty()) {
            screen[screen.size() - 3] = message;
        }
        for (auto& line : screen) {
            line = terminal_text(line, columns - 1);
        }
        return screen;
    }
    std::ranges::fill(screen, "");
    const size_t width = columns - 1;
    screen[0] = string(packet_view ? "ENTITY PACKET" : "ENTITIES") + " | session " + (session ? to_string(*session) : "none") + (paused ? " | PAUSED SNAPSHOT" : " | LIVE");
    screen[1] = "Received originals only | injected sends excluded";
    const bool enabled = history_id ? timeline.enabled : entities.enabled;
    const auto& stats = history_id ? timeline.stats : entities.stats;
    if (history_id) {
        screen[2] = "ID " + to_string(*history_id) + " | lifetime " + to_string(history_generation);
        screen[2] += " | " + to_string(lifetimes.size()) + "/" + to_string(matching_lifetimes) + " lifetimes";
        screen[2] += " | " + to_string(timeline.entries.size()) + "/" + to_string(timeline.matching_events) + " events";
    } else {
        screen[2] = include_closed ? "All retained lifetimes" : "Open lifetimes";
        screen[2] += " | " + to_string(entities.entries.size()) + "/" + to_string(entities.matches) + " matches";
        screen[2] += " | filter: " + (filter.empty() ? "any" : filter);
    }
    screen[3] = history_id ? "Newest first; up to 20 lifetimes and 40 events per lifetime." : "Newest 50 shown; decimal = exact ID; name: and uuid: select explicit searches.";
    if (lifetimes.size() > MAXIMUM_DISPLAYED_LIFETIMES) {
        screen[3] = "20 newest lifetimes plus the selected older lifetime; 40 newest events each.";
    }
    const size_t left_width = min(columns / 3, size_t{60});
    const size_t right_width = width - left_width - 3;
    vector<string> wrapped;
    vector<string> content;
    if (enabled) {
        content = details();
    } else if (session) {
        content.emplace_back("Entity tracking unavailable for this session.");
    } else {
        content.emplace_back("No active session. Entity snapshots were cleared.");
    }
    for (const auto& line : content) {
        const auto safe = terminal_text(line, MAXIMUM_ENTITY_DETAIL_LINE_CHARACTERS);
        if (safe.empty()) {
            wrapped.emplace_back("");
        }
        for (size_t start = 0; start < safe.size(); start += right_width) {
            wrapped.push_back(safe.substr(start, right_width));
        }
    }
    const size_t body_rows = screen.size() - 9;
    const size_t detail_first = min(detail_offset, wrapped.size() > body_rows ? wrapped.size() - body_rows : 0);
    const size_t index = history_id ? event_index : selected;
    const size_t first = index >= body_rows ? index - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        const size_t item = first + row;
        string left;
        if (history_id && item < timeline.entries.size()) {
            const auto& event = timeline.entries[item];
            left = string(item == index ? "> " : "  ") + to_string(event.sequence) + (event.direction == PacketDirection::ClientToServer ? " c2s " : " s2c ") + event.packet_name;
        } else if (!history_id && item < entities.entries.size()) {
            const auto& entity = entities.entries[item];
            left = string(item == index ? "> " : "  ") + to_string(entity.id) + ":" + to_string(entity.generation) + " " + entity.name.value_or("unknown");
        }
        auto padded = terminal_text(left, left_width);
        padded.resize(left_width, ' ');
        screen[4 + row] = padded + " | " + (detail_first + row < wrapped.size() ? wrapped[detail_first + row] : "");
    }
    screen[screen.size() - 5] = "Retained: " + to_string(stats.entities) + " lifetimes, " + to_string(stats.history) + " events | evicted: " + to_string(stats.evicted_entities) + "/" + to_string(stats.evicted_history);
    screen[screen.size() - 4] = "Skipped packets: " + to_string(stats.skipped_packets) + " | partial ID references: " + to_string(stats.partial_references) + " | profiles evicted: " + to_string(stats.evicted_profiles);
    if (packet_view) {
        screen[screen.size() - 3] = "u: byte inspector | n: create draft | b: timeline | { }: detail scroll";
    } else if (history_id) {
        screen[screen.size() - 3] = "Enter: packet | u: bytes | n: draft | [ ] lifetime | b: entities | { } scroll";
    } else {
        screen[screen.size() - 3] = "Enter: lifetime timeline | /: name/UUID/ID | a: open/all | x: clear";
    }
    if (editing_filter) {
        const string prefix = "Filter (Enter apply, Ctrl+U clear, Esc cancel): ";
        const size_t available = width > prefix.size() ? width - prefix.size() : 0;
        screen[screen.size() - 2] = prefix + input.substr(input.size() > available ? input.size() - available : 0);
        if (!message.empty()) {
            screen[screen.size() - 3] = message;
        }
    } else {
        screen[screen.size() - 2] = message;
    }
    screen.back() = packet_view ? "Arrows/j/k PgUp/PgDn scroll | Tab session | Esc packets | Nothing sent" : "Arrows/j/k PgUp/PgDn select | Space live/pause | Tab session | Esc packets";
    for (auto& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

}
