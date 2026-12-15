// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiEntities.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::getline;
using std::istringstream;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

namespace {

constexpr size_t MAXIMUM_ENTITY_INSPECTION_BYTES = 64 * 1024;
constexpr size_t MAXIMUM_ENTITY_DETAIL_LINES = 8192;
constexpr size_t MAXIMUM_ENTITY_FILTER_CHARACTERS = 128;

size_t shifted(size_t index, int offset, size_t count) {
    if (!count) {
        return 0;
    }

    return static_cast<size_t>(clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(count - 1)));
}

}

TuiEntities::TuiEntities(EntityWorkspaceAccess access) : access(std::move(access)) {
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
        message = community_messages().text("tui.entities.select_a_retained_entity_event_first");

        return false;
    }

    if (packet && packet->sequence == event->sequence) {
        return true;
    }

    clear_packet();

    if (!access.packet) {
        message = community_messages().text("tui.entities.raw_packet_lookup_is_unavailable_for_this_session");

        return false;
    }

    auto retained = access.packet(*session, event->sequence);

    if (!retained) {
        message = retained.error();

        return false;
    }

    if (
        retained->sequence != event->sequence ||
        retained->injected ||
        retained->context.state != ProtocolState::Play ||
        !is_supported_interception_protocol(retained->context.protocol_version) ||
        retained->context.direction != event->direction ||
        retained->packet.identifier != event->packet_id
    ) {
        message = community_messages().text("tui.entities.retained_packet_does_not_match_this_entity_event_packet");

        return false;
    }

    if (retained->packet.payload.size() > MAXIMUM_ENTITY_INSPECTION_BYTES) {
        message = community_messages().text("tui.entities.packet_exceeds_the_64_kib_inspection_limit_timeline_metadata");

        return false;
    }

    packet = std::move(*retained);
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
            packet_description.push_back(std::move(line));
        }
    }

    if (bytes) {
        inspector.open(*session, *packet, community_messages().text("tui.entities.entity_event_original", {{"packet_sequence", to_string(packet->sequence)}}));
    } else {
        inspector.close();
    }
}

optional<PacketHistoryEntry> TuiEntities::packet_for_draft() {
    return retain_packet() ? packet : optional<PacketHistoryEntry>{};
}

void TuiEntities::report(string text) {
    message = std::move(text);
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
        message = next_session ? community_messages().text("tui.entities.connection_changed_entity_selection_cleared") : community_messages().text("tui.entities.connection_closed_entity_snapshots_cleared");
    }

    if (!paused && !input_active()) {
        reload(true);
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

    if (
        !entities.enabled ||
        entities.session.empty() ||
        entities.dimension.empty() ||
        !entities.world_sequence ||
        !player ||
        !player->local_player ||
        player->protocol != entity.protocol ||
        player->state != EntityState::Spawned ||
        entity.state != EntityState::Spawned ||
        player->world != entity.world ||
        !player->position ||
        !entity.position ||
        !player->position_issue.empty() ||
        !entity.position_issue.empty() ||
        !entities.orientation.issue.empty()
    ) {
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

void TuiEntities::reload(bool live_refresh) {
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
    const auto id = previous ? previous->id : 0;
    EntitySnapshot next;

    if (access.named_snapshot && server) {
        const auto named = aliases.matching_uuids(*server, filter);
        next = access.named_snapshot(*session, filter, include_closed, named);
    } else if (access.snapshot) {
        next = access.snapshot(*session, filter, include_closed);
    }

    const bool same_source = next.session == entities.session &&
        next.protocol_generation == entities.protocol_generation &&
        next.world_sequence == entities.world_sequence;
    const bool awaiting_selection = live_refresh && !selected;
    entities = std::move(next);
    selected.reset();
    sort_entities();

    if (awaiting_selection) {
        return;
    }

    selected = 0;
    if (!generation) {
        return;
    }

    const auto found = std::ranges::find_if(entities.entries, [id, generation](const auto& entry) {
        return entry.id == id && entry.generation == generation;
    });

    if (same_source && found != entities.entries.end()) {
        selected = static_cast<size_t>(found - entities.entries.begin());
    } else if (entities.entries.empty() || (live_refresh && (!same_source || entities.entries.front().id == id))) {
        selected.reset();
        message = community_messages().text("tui.entities.previous_lifetime_is_outside_these_results_no_entity_selected");
    } else {
        message = community_messages().text("tui.entities.previous_lifetime_is_outside_these_results_selected_lifetime", {{"front_id", to_string(entities.entries.front().id)}, {"front_generation", to_string(entities.entries.front().generation)}});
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
    lifetimes = std::move(all.lifetimes);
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
            message = community_messages().text("tui.entities.selected_event_is_no_longer_retained_showing_the_newest");
        }
    }
}

void TuiEntities::open_history() {
    const auto* entity = selected_entity();

    if (!entity) {
        message = community_messages().text("tui.entities.select_a_retained_entity_lifetime_first");

        return;
    }

    history_id = entity->id;
    history_generation = entity->generation;
    event_index = 0;
    detail_offset = 0;
    reload_history();
    paused = true;
    message = community_messages().text("tui.entities.timeline_snapshot_paused");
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

    return selected && *selected < entities.entries.size() ? &entities.entries[*selected] : nullptr;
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
        selected = selected ? shifted(*selected, offset, entities.entries.size()) : 0;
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
    text_input.reset();
    input.clear();
}

void TuiEntities::paste_character(unsigned char value) {
    if (!input_active()) {
        return;
    }

    text_input.append(input, value, editing_alias ? MAXIMUM_ENTITY_ALIAS_BYTES : MAXIMUM_ENTITY_FILTER_CHARACTERS);

    if (text_input.failed()) {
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

    if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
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
        if (!text_input.ready()) {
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
        message = community_messages().text("tui.entities.select_an_entity_with_an_observed_uuid_and_known");

        return;
    }

    if (!alias_error.empty() || access.aliases_file.empty()) {
        message = alias_error.empty() ? community_messages().text("tui.entities.entity_alias_storage_is_unavailable") : alias_error;

        return;
    }

    editing_alias = true;
    paused = true;
    input = alias(*entity).value_or("");
    text_input.reset();
    message = community_messages().text("tui.entities.local_alias_for_this_server_and_uuid_leave_empty");
}

void TuiEntities::alias_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (!text_input.ready()) {
            message = text_input.error();

            return;
        }

        const auto* entity = selected_entity();
        const auto current_server = session && access.server ? access.server(*session) : std::nullopt;

        if (!entity || !entity->uuid || !server || current_server != server) {
            cancel_input();
            message = community_messages().text("tui.entities.entity_alias_cancelled_because_its_session_or_server_changed");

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

        message = removed ? community_messages().text("tui.entities.local_alias_removed_observed_identity_is_unchanged") : community_messages().text("tui.entities.local_alias_saved_for_this_server_uuid_restored_when");
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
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
            Sort next = Sort::Distance;

            if (value == 'i') {
                next = Sort::Id;
            } else if (value == 't') {
                next = Sort::Name;
            }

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

}
