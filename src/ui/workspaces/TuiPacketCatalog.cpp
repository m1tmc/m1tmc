// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiPacketCatalog.hpp"

#include "ui/localization/Localization.hpp"

#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace m1tmc {

using std::clamp;
using std::find_if;
using std::int32_t;
using std::max;
using std::min;
using std::nullopt;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

string phase_name(optional<ProtocolState> phase) {
    if (!phase) {
        return community_messages().text("tui.packetcatalog.all");
    }

    switch (*phase) {
        case ProtocolState::Handshake:
            return "Handshake";
        case ProtocolState::Status:
            return "Status";
        case ProtocolState::Login:
            return "Login";
        case ProtocolState::Configuration:
            return "Configuration";
        case ProtocolState::Play:
            return "Play";
    }

    return community_messages().text("tui.model.unknown");
}

string direction_name(optional<PacketDirection> direction) {
    if (!direction) {
        return community_messages().text("tui.connection.both");
    }

    return *direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
}

string entry_label(const PacketCatalogEntry& entry) {
    ostringstream text;
    text << phase_name(entry.context.state) << ' ' << direction_name(entry.context.direction) << " 0x" << std::hex << entry.identifier << ' ' << entry.name;

    return text.str();
}

string lowercase(string text) {
    for (char& character : text) {
        if (character >= 'A' && character <= 'Z') {
            character += 'a' - 'A';
        }
    }

    return text;
}

}

void TuiPacketCatalog::refresh(const vector<SessionSnapshot>& sessions, optional<uint64_t> selected_session) {
    const auto current = find_if(sessions.begin(), sessions.end(), [selected_session](const auto& item) { return item.number == selected_session; });
    session = current == sessions.end() ? nullopt : optional<SessionSnapshot>{*current};

    if (following_session && session) {
        protocol = session->protocol;
    }

    if (protocol != loaded_protocol) {
        rebuild();
    }
}

void TuiPacketCatalog::rebuild() {
    loaded_protocol = protocol;
    entries = protocol ? packet_catalog(*protocol) : vector<PacketCatalogEntry>{};
    filter_entries();
}

void TuiPacketCatalog::filter_entries() {
    matches.clear();
    const auto needle = lowercase(query);

    for (size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];

        if (
            (!phase || *phase == entry.context.state) &&
            (!direction || *direction == entry.context.direction) &&
            lowercase(entry_label(entry)).contains(needle)
        ) {
            matches.push_back(index);
        }
    }

    selected = 0;
    detail_offset = 0;
}

bool TuiPacketCatalog::set_search(string_view text) {
    if (text.size() > 64 || terminal_text(text, text.size()) != text) {
        message = community_messages().text("tui.packetcatalog.search_must_contain_printable_utf_8_text_within_64");

        return false;
    }

    query = text;
    filter_entries();
    message.clear();

    return true;
}

bool TuiPacketCatalog::set_protocol(string_view text) {
    int32_t number = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);

    if (
        text.empty() ||
        parsed.ec != std::errc{} ||
        parsed.ptr != text.data() + text.size() ||
        !get_protocol_definition(number)
    ) {
        message = community_messages().text("tui.packetcatalog.choose_a_supported_protocol_number_the_supported_list_is");

        return false;
    }

    protocol = number;
    following_session = false;
    rebuild();
    message = community_messages().text("tui.packetcatalog.browsing_protocol_this_does_not_change_the_connection_protocol", {{"number", to_string(number)}});

    return true;
}

void TuiPacketCatalog::follow_session() {
    following_session = true;

    if (session) {
        protocol = session->protocol;
        rebuild();
    }

    message = community_messages().text("tui.packetcatalog.following_the_selected_connection_protocol_when_available");
}

void TuiPacketCatalog::set_phase(ProtocolState state) {
    phase = state;
    filter_entries();
}

void TuiPacketCatalog::select_packet(PacketDirection direction, int32_t identifier) {
    for (size_t index = 0; index < matches.size(); ++index) {
        const auto& entry = entries[matches[index]];

        if (entry.context.direction == direction && entry.identifier == identifier) {
            selected = index;

            return;
        }
    }
}

void TuiPacketCatalog::cycle_phase() {
    if (!phase) {
        phase = ProtocolState::Handshake;
    } else if (*phase == ProtocolState::Play) {
        phase.reset();
    } else {
        phase = static_cast<ProtocolState>(static_cast<int>(*phase) + 1);
    }

    filter_entries();
    message.clear();
}

void TuiPacketCatalog::cycle_direction() {
    if (!direction) {
        direction = PacketDirection::ClientToServer;
    } else if (*direction == PacketDirection::ClientToServer) {
        direction = PacketDirection::ServerToClient;
    } else {
        direction.reset();
    }

    filter_entries();
    message.clear();
}

void TuiPacketCatalog::clear_filters() {
    query.clear();
    phase.reset();
    direction.reset();
    filter_entries();
    message = community_messages().text("tui.packetcatalog.catalog_search_state_and_direction_filters_cleared");
}

void TuiPacketCatalog::navigate(int offset) {
    const auto next = static_cast<long long>(selected) + offset;
    selected = static_cast<size_t>(clamp(next, 0LL, matches.empty() ? 0LL : static_cast<long long>(matches.size() - 1)));
    detail_offset = 0;
}

void TuiPacketCatalog::scroll_to(size_t offset) {
    detail_offset = offset;
}

void TuiPacketCatalog::scroll(int offset) {
    detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + offset, 0LL, 8192LL));
}

const PacketCatalogEntry* TuiPacketCatalog::selected_packet() const {
    return selected < matches.size() ? &entries[matches[selected]] : nullptr;
}

bool TuiPacketCatalog::can_create_draft() const {
    const auto entry = selected_packet();

    return entry &&
        session &&
        session->state == ProtocolState::Play &&
        entry->context.state == ProtocolState::Play &&
        session->protocol == entry->context.protocol_version;
}

const string& TuiPacketCatalog::search_text() const {
    return query;
}

string TuiPacketCatalog::protocol_text() const {
    return protocol ? to_string(*protocol) : string{};
}

TuiPage TuiPacketCatalog::render(size_t columns, size_t rows, const vector<string>& connection_status) const {
    TuiPage page;
    page.resizable = true;
    page.title = community_messages().text("tui.packetcatalog.packets_catalog");
    page.status = connection_status;
    const auto definition = protocol ? get_protocol_definition(*protocol) : nullptr;
    string reference = protocol ? to_string(*protocol) : community_messages().text("tui.packetcatalog.unknown");

    if (definition) {
        reference += " (" + string(definition->releases) + ')';
    }

    const auto reference_key = following_session ? "tui.packetcatalog.reference_following" : "tui.packetcatalog.reference_manual";
    page.status.push_back(community_messages().text(reference_key, {{"reference", reference}}));
    page.status.push_back((query.empty() ? community_messages().text("tui.packetcatalog.state_direction_2", {{"phase_name_phase", phase_name(phase)}, {"direction_name_direction", direction_name(direction)}}) : community_messages().text("tui.packetcatalog.state_direction_search", {{"phase_name_phase", phase_name(phase)}, {"direction_name_direction", direction_name(direction)}, {"query", query}})));
    page.primary.title = community_messages().text("tui.packetcatalog.known_packet_types", {{"matches_count", to_string(matches.size())}, {"entries_count", to_string(entries.size())}});
    page.primary.wrap = false;
    page.primary.selectable = !matches.empty();

    if (!matches.empty()) {
        page.primary.selected = selected;
    }

    for (const auto index : matches) {
        page.primary.lines.push_back(entry_label(entries[index]));
        tui_highlight_packet(page.primary, page.primary.lines.size() - 1, entries[index].name);
    }

    if (matches.empty()) {
        page.primary.lines = {entries.empty() ? community_messages().text("tui.packetcatalog.no_catalog_for_this_protocol") : community_messages().text("tui.packetcatalog.no_packet_types_match_use_a_to_clear_filters")};
    }

    const auto entry = selected_packet();
    vector<string> detail;
    bool template_available = false;

    if (entry) {
        detail.push_back(entry_label(*entry));
        detail.push_back((entry->context.direction == PacketDirection::ClientToServer ? community_messages().text("tui.packetcatalog.protocol_destination_server", {{"context_protocol_version", to_string(entry->context.protocol_version)}}) : community_messages().text("tui.packetcatalog.protocol_destination_client", {{"context_protocol_version", to_string(entry->context.protocol_version)}})));
        detail.push_back(community_messages().text("tui.packetcatalog.n_creates_a_repeater_draft_from_a_retained_example"));
        const auto packet = make_packet_template(*entry);
        template_available = packet.has_value();
        detail.push_back(packet ? community_messages().text("tui.packetcatalog.t_creates_a_byte_editable_template_review_its_defaults", {{"packet_payload_count", to_string(packet->payload.size())}}) : packet.error());
        detail.push_back(community_messages().text("tui.packetcatalog.templates_require_review_ids_coordinates_and_other_values_are"));

        if (!can_create_draft()) {
            detail.push_back(community_messages().text("tui.packetcatalog.creating_a_draft_requires_a_matching_active_play_connection"));
        }

        detail.push_back("");
        detail.push_back(community_messages().text("tui.packetcatalog.field_layout"));
        const auto fields = packet_catalog_structure(*entry);
        detail.insert(detail.end(), fields.begin(), fields.end());
    }

    detail.push_back("");
    detail.push_back(community_messages().text("tui.packetcatalog.coverage_all_bundled_play_names_other_states_list_the"));
    detail.push_back(community_messages().text("tui.packetcatalog.layouts_may_contain_runtime_conditions_or_opaque_data_a"));
    detail.push_back(community_messages().text("tui.packetcatalog.protocol_browsing_changes_only_this_reference_retained_examples_come"));
    detail.push_back(community_messages().text("tui.packetcatalog.search_matches_names_state_direction_or_hex_id_p"));
    string supported = community_messages().text("tui.packetcatalog.supported_protocol_numbers");

    for (const auto& item : supported_protocols()) {
        supported += " " + to_string(item.version);
    }

    detail.push_back(supported);
    page.stacked = columns < 110;
    page.primary_columns = columns * 45 / 100;
    page.secondary.title = community_messages().text("tui.packetcatalog.packet_type_and_structure");
    page.secondary.lines = detail;
    page.secondary.offset = detail_offset;
    page.message = message;
    page.shortcuts = {community_messages().text("tui.packetcatalog.reference_only_drafts_stay_local_sending_still_requires_confirmation")};
    page.actions = {
        {community_messages().text("tui.interception.search"), '/'},
        {community_messages().text("tui.packetcatalog.s_state"), 's'},
        {community_messages().text("tui.model.d_direction"), 'd'},
        {community_messages().text("tui.packetcatalog.p_protocol"), 'p'},
        {community_messages().text("tui.packetcatalog.p_follow_connection"), 'P'},
        {community_messages().text("tui.model.a_clear_filters"), 'a'},
        {community_messages().text("tui.packetcatalog.n_from_retained"), 'n', can_create_draft()},
        {community_messages().text("tui.packetcatalog.t_create_template"), 't', can_create_draft() && template_available}
    };
    page.primary_rows = min({max(size_t{1}, matches.size()), size_t{8}, max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

}
