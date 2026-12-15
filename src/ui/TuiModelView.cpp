// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiModel.hpp"

#include "ui/localization/Localization.hpp"
#include "ui/components/TuiTextInput.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::int32_t;
using std::min;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

string state_name(ProtocolState state) {
    switch (state) {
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

string identifier_text(int32_t identifier) {
    ostringstream text;
    text << "0x" << std::hex << identifier;

    return text.str();
}

string filter_direction(const PacketHistoryFilter& filter) {
    if (!filter.direction) {
        return community_messages().text("tui.model.both_directions");
    }

    return *filter.direction == PacketDirection::ClientToServer ? community_messages().text("tui.model.client_to_server") : community_messages().text("tui.model.server_to_client");
}

string filter_origin(const PacketHistoryFilter& filter) {
    if (!filter.injected) {
        return community_messages().text("tui.model.all_traffic");
    }

    return *filter.injected ? community_messages().text("tui.model.injected_packets") : community_messages().text("tui.model.received_traffic");
}

string packet_types_text(const vector<PacketHistoryExclusion>& types) {
    string text;

    for (const auto& type : types) {
        if (!text.empty()) {
            text += ',';
        }

        if (type.direction) {
            text += *type.direction == PacketDirection::ClientToServer ? "c2s:" : "s2c:";
        }

        text += identifier_text(type.identifier);
    }

    return text;
}

}

string TuiModel::size_filter_text() const {
    if (!filter.minimum_bytes && !filter.maximum_bytes) {
        return community_messages().text("tui.model.any");
    }

    return community_messages().text("tui.model.bytes", {{"minimum_bytes_value_or", to_string(filter.minimum_bytes.value_or(0))}, {"value_or_maximum_size_filter_bytes", to_string(filter.maximum_bytes.value_or(MAXIMUM_SIZE_FILTER_BYTES))}});
}

string TuiModel::exclusions_text() const {
    return packet_types_text(filter.excluded);
}

string TuiModel::watches_text() const {
    return packet_types_text(watches);
}

vector<string> TuiModel::connection_status() const {
    vector<string> lines;
    const SessionSnapshot* current = session ? find_session(*session) : nullptr;

    if (current) {
        const char* sending_key = "tui.model.phase_forward_only";

        if (current->ready) {
            sending_key = "tui.model.phase_sending_ready";
        } else if (current->inspecting) {
            sending_key = "tui.model.phase_sending_unavailable";
        }

        lines.push_back(community_messages().text(sending_key, {{"phase", current->phase_label()}}));

        if (sessions.size() > 1) {
            lines.push_back(community_messages().text("tui.model.connection_of_session_tab_chooses_another_connection", {{"sessions_data", to_string(static_cast<size_t>(current - sessions.data()) + 1)}, {"sessions_count", to_string(sessions.size())}, {"current_number", to_string(current->number)}}));
        }
    } else {
        lines.push_back(sessions.empty() ? community_messages().text("tui.model.no_active_connection_join_minecraft_through_the_proxy") : community_messages().text("tui.model.choose_a_connection_with_tab_before_using_packet_actions"));
    }

    return lines;
}

vector<string> TuiModel::operational_status() const {
    vector<string> lines{community_messages().text("tui.model.selected_connection")};
    const auto* current = session ? find_session(*session) : nullptr;

    if (!current) {
        lines.push_back(sessions.empty() ? community_messages().text("tui.model.no_active_minecraft_connection") : community_messages().text("tui.model.choose_a_connection_with_tab_to_inspect_its_status"));
        return lines;
    }

    if (sessions.size() > 1) {
        lines.push_back(community_messages().text("tui.model.connection_of_tab_changes_selection", {{"sessions_data", to_string(static_cast<size_t>(current - sessions.data()) + 1)}, {"sessions_count", to_string(sessions.size())}}));
    }

    lines.push_back(current->inspecting ? current->connection_label() : community_messages().text("tui.model.last_observed_connection", {{"connection", current->connection_label()}}));
    lines.push_back((current->encrypted || current->wire_encrypted ? (!current->inspecting && !current->wire_encrypted && !current->encrypted ? community_messages().text("tui.model.encryption_enabled_at_last_observation") : community_messages().text("tui.model.encryption_enabled")) : (!current->inspecting && !current->wire_encrypted && !current->encrypted ? community_messages().text("tui.model.encryption_not_enabled_at_last_observation") : community_messages().text("tui.model.encryption_not_enabled"))));
    lines.push_back((current->compression_threshold ? (current->inspecting ? community_messages().text("tui.model.compression_threshold_bytes", {{"current_compression_threshold", to_string(*current->compression_threshold)}}) : community_messages().text("tui.model.compression_threshold_bytes_last_observed", {{"current_compression_threshold", to_string(*current->compression_threshold)}})) : (current->inspecting ? community_messages().text("tui.model.compression_not_enabled") : community_messages().text("tui.model.compression_not_enabled_last_observed"))));
    string inspection = community_messages().text("tui.model.encrypted_traffic_play_not_ready");

    if (!current->inspecting) {
        inspection = community_messages().text("tui.model.relay_only_current_phase_unavailable");
    } else if (!current->encrypted) {
        inspection = community_messages().text("tui.model.plaintext_traffic");
    } else if (current->ready) {
        inspection = community_messages().text("tui.model.encrypted_play_ready");
    }

    lines.push_back(community_messages().text("tui.model.inspection", {{"inspection", inspection}}));
    lines.push_back((current->ready ? community_messages().text("tui.model.packet_sending_available") : community_messages().text("tui.model.packet_sending_unavailable")));
    lines.push_back(community_messages().text("tui.model.socket_bytes_written_this_connection_c2s_b_s2c_b", {{"current_client_bytes", to_string(current->client_bytes)}, {"current_server_bytes", to_string(current->server_bytes)}}));
    lines.push_back(community_messages().text("tui.model.outbound_queue_writes_b", {{"current_delayed_writes", to_string(current->delayed_writes)}, {"current_delayed_write_bytes", to_string(current->delayed_write_bytes)}}));

    if (current->c2s_delay_ms || current->s2c_delay_ms) {
        lines.push_back(community_messages().text("tui.model.network_delay_c2s_ms_s2c_ms", {{"current_c2s_delay_ms", to_string(current->c2s_delay_ms)}, {"current_s2c_delay_ms", to_string(current->s2c_delay_ms)}}));
    }

    return lines;
}

vector<string> TuiModel::status_lines() const {
    auto lines = operational_status();
    const SessionSnapshot* current = session ? find_session(*session) : nullptr;

    if (current) {
        lines.push_back(community_messages().text("tui.model.session", {{"current_number", to_string(current->number)}, {"current_connection_label", current->connection_label()}}));
        lines.push_back(community_messages().text("tui.model.protocol_generation", {{"current_protocol_generation", to_string(current->protocol_generation)}}));
        lines.push_back(community_messages().text("tui.model.observation_sequence", {{"current_observation_sequence", to_string(current->observation_sequence)}}));
    }

    if (sessions.size() > 1) {
        lines.insert(lines.end(), {"", community_messages().text("tui.model.active_minecraft_sessions")});

        for (size_t index = 0; index < sessions.size(); ++index) {
            const auto& connection = sessions[index];
            const char* connection_key = "tui.model.connection_2";

            if (connection.number == session) {
                connection_key = connection.inspecting ? "tui.model.connection_selected" : "tui.model.connection_selected_last_observed";
            } else if (!connection.inspecting) {
                connection_key = "tui.model.connection_last_observed";
            }

            lines.push_back(community_messages().text(connection_key, {{"index", to_string(index + 1)}, {"connection_connection_label", connection.connection_label()}}));
        }
    }

    lines.insert(lines.end(), {"", community_messages().text("tui.model.packet_retention_and_display")});

    if (packet_list_visible()) {
        lines.push_back(community_messages().text("tui.model.displayed_packet_snapshot_retained_not_live_counters_packets_b", {{"history_retained", to_string(history.retained)}, {"history_retained_bytes", to_string(history.retained_bytes)}, {"history_evicted", to_string(history.evicted)}, {"history_skipped", to_string(history.skipped)}}));
    } else {
        lines.push_back(community_messages().text("tui.model.history_counters_open_live_or_watched_traffic_to_load"));
    }

    lines.push_back(community_messages().text("tui.model.live_display_filters_and"));
    lines.push_back((filter.identifier ? community_messages().text("tui.model.direction_id", {{"filter_direction_filter", string(filter_direction(filter))}, {"state", identifier_text(*filter.identifier)}}) : community_messages().text("tui.model.direction_id_all", {{"filter_direction_filter", string(filter_direction(filter))}})));
    lines.push_back((filter.name.empty() ? community_messages().text("tui.model.name_contains_case_insensitive_any") : community_messages().text("tui.model.name_contains_case_insensitive", {{"state", filter.name}})));
    lines.push_back(community_messages().text("tui.model.origin_payload_bytes", {{"filter_origin_filter", string(filter_origin(filter))}, {"size_filter_text", size_filter_text()}}));
    lines.push_back((filter.excluded.empty() ? community_messages().text("tui.model.hidden_play_types_live_only_none") : community_messages().text("tui.model.hidden_play_types_live_only", {{"state", exclusions_text()}})));
    lines.push_back(community_messages().text("tui.model.pinned_packets_32_1048576_bytes_across_active_connections", {{"bookmarks_count", to_string(bookmarks.size())}, {"bookmark_bytes", to_string(bookmark_bytes)}}));
    lines.push_back(community_messages().text("tui.model.pins_are_kept_in_memory_and_expire_when_their"));
    lines.push_back((watches.empty() ? community_messages().text("tui.model.watched_play_types_none") : community_messages().text("tui.model.watched_play_types", {{"state", watches_text()}})));
    lines.push_back(community_messages().text("tui.model.hidden_and_watched_type_lists_apply_across_sessions_in"));

    return lines;
}

string TuiModel::packet_row(const PacketHistoryEntry& entry, bool current, size_t sequence_width, size_t identifier_width, size_t size_width) const {
    ostringstream row;
    row << (current ? "> " : "  ") << std::setw(static_cast<int>(sequence_width)) << entry.sequence << ' '
        << (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << ' ' << std::left << std::setw(static_cast<int>(identifier_width)) << identifier_text(entry.packet.identifier) << ' ' << std::right << std::setw(static_cast<int>(size_width)) << entry.packet.payload.size() << "B " << packet_name(entry.packet, entry.context);

    if (is_bookmarked(entry.sequence)) {
        row << community_messages().text("tui.model.pin");
    }

    if (entry.injected) {
        row << " *";
    }

    return row.str();
}

TuiPanel TuiModel::packet_details() const {
    TuiPanel panel;

    if (history.entries.empty()) {
        const auto* current = session ? find_session(*session) : nullptr;

        if (!current) {
            panel.lines = sessions.empty() ? vector<string>{community_messages().text("tui.model.start_on_home_then_connect_minecraft_to_the_join")}
                                          : vector<string>{community_messages().text("tui.model.choose_a_connection_with_tab"), community_messages().text("tui.model.packet_actions_use_only_the_chosen_connection")};

            return panel;
        }

        if (bookmarks_only) {
            panel.lines = {
                community_messages().text("tui.model.no_pinned_packets_match_this_view"),
                community_messages().text("tui.model.b_pins_a_selected_packet_b_returns_to_all"),
                community_messages().text("tui.model.pins_survive_history_eviction_but_expire_with_their_session"),
                community_messages().text("tui.model.ctrl_f_reviews_filters_a_clears_them")
            };

            return panel;
        }

        if (!current->inspecting) {
            panel.lines = {
                community_messages().text("tui.model.this_session_is_relaying_traffic_without_packet_inspection"),
                community_messages().text("tui.model.choose_an_inspection_mode_in_settings_then_restart_the")
            };

            return panel;
        }

        if (current->state != ProtocolState::Play) {
            panel.lines = {
                community_messages().text("tui.model.waiting_for_play_packets"),
                community_messages().text("tui.model.current_phase", {{"current_state", state_name(current->state)}}),
                community_messages().text("tui.model.packet_history_appears_after_login_and_configuration_finish")
            };

            return panel;
        }

        if (watch_traffic) {
            panel.lines = {
                community_messages().text("tui.model.no_retained_packets_match_this_watched_type"),
                community_messages().text("tui.model.wait_for_matching_traffic_or_press_esc_to_choose"),
                community_messages().text("tui.model.watching_does_not_recover_evicted_or_skipped_packets_space")
            };

            return panel;
        }

        if (!filter_summary().empty()) {
            panel.lines = {
                community_messages().text("tui.model.no_packets_match_these_display_filters"),
                community_messages().text("tui.model.ctrl_f_reviews_the_filters_a_clears_all_filters"),
                community_messages().text("tui.model.filtering_this_view_does_not_change_traffic_or_file")
            };

            return panel;
        }

        panel.lines = {
            paused ? community_messages().text("tui.model.the_view_is_paused_with_no_retained_packets") : community_messages().text("tui.model.no_play_packets_retained_yet"),
            community_messages().text("tui.model.space_resumes_the_view_traffic_continues_while_the_view"),
            community_messages().text("tui.model.f8_shows_history_retention_and_file_capture_status")
        };

        return panel;
    }

    const auto& entry = history.entries[selected];
    auto& detail = panel.lines;
    detail.push_back(community_messages().text("tui.model.name", {{"entry_context", packet_name(entry.packet, entry.context)}}));
    detail.push_back("#" + to_string(entry.sequence) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | " + identifier_text(entry.packet.identifier));
    const char* origin_key = "tui.model.bytes_received_traffic_to_client";

    if (entry.injected) {
        origin_key = entry.context.direction == PacketDirection::ClientToServer ? "tui.model.bytes_injected_packet_to_server" : "tui.model.bytes_injected_packet_to_client";
    } else if (entry.context.direction == PacketDirection::ClientToServer) {
        origin_key = "tui.model.bytes_received_traffic_to_server";
    }

    detail.push_back(community_messages().text(origin_key, {{"packet_payload_count", to_string(entry.packet.payload.size())}}));
    const auto decoded = decode_packet_structure(entry.packet, entry.context);
    const auto fields = wrap_terminal_lines(describe_packet_structure(decoded, entry.packet.payload.size(), {}, false), 4096);
    const auto structure_row = detail.size();
    detail.insert(detail.end(), fields.begin(), fields.end());

    panel.styles.resize(detail.size());

    for (size_t row = 0; row < detail.size(); ++row) {
        detail[row] = terminal_text(detail[row], 4096);
        panel.styles[row] = tui_packet_field_styles(detail[row]);
    }

    const auto name = packet_name(entry.packet, entry.context);
    const auto name_offset = detail.front().find(name);

    if (name_offset != string::npos) {
        panel.styles.front() = {{name_offset, name.size(), TuiTone::Accent}};
    }

    if (!fields.empty()) {
        const auto tone = decoded.status == StructuredDecodeStatus::Malformed ? TuiTone::Error : decoded.status == StructuredDecodeStatus::Complete ? TuiTone::Value : TuiTone::Modified;
        panel.styles[structure_row] = {{0, detail[structure_row].size(), tone}};
    }

    if (decoded.consumed < entry.packet.payload.size() && !fields.empty()) {
        panel.styles.back() = {{0, detail.back().size(), TuiTone::Muted}};
    }

    panel.divider_row = detail.size();
    detail.push_back(community_messages().text("tui.model.payload_preview"));
    panel.styles.push_back({{0, detail.back().size(), TuiTone::Muted}});
    constexpr size_t PREVIEW_BYTES = 32;

    for (size_t start = 0; start < min(entry.packet.payload.size(), PREVIEW_BYTES); start += 8) {
        ostringstream preview;
        preview << std::hex << std::setfill('0') << std::setw(8) << start << "  ";
        string ascii;

        for (size_t index = start; index < start + 8; ++index) {
            if (index == start + 4) {
                preview << ' ';
            }

            if (index < entry.packet.payload.size()) {
                const auto value = std::to_integer<unsigned int>(entry.packet.payload[index]);
                preview << std::setw(2) << value << ' ';
                ascii += value >= ' ' && value <= '~' ? static_cast<char>(value) : '.';
            } else {
                preview << "   ";
                ascii += ' ';
            }
        }

        preview << " |" << ascii << '|';
        detail.push_back(preview.str());
        panel.styles.push_back({{0, 10, TuiTone::Muted}, {10, detail.back().size() - 10, TuiTone::Data}});
    }

    if (entry.packet.payload.size() > PREVIEW_BYTES) {
        detail.push_back(community_messages().text("tui.model.bytes_u_opens_the_complete_payload", {{"size_preview_bytes", to_string(entry.packet.payload.size() - PREVIEW_BYTES)}}));
    }

    return panel;
}

string TuiModel::filter_summary() const {
    vector<string> parts;

    if (filter.identifier) {
        parts.push_back(community_messages().text("tui.model.id", {{"filter_identifier", identifier_text(*filter.identifier)}}));
    }

    if (!filter.name.empty()) {
        parts.push_back(community_messages().text("tui.model.name_3", {{"filter_name", filter.name}}));
    }

    if (filter.direction) {
        parts.emplace_back(filter_direction(filter));
    }

    if (filter.injected) {
        parts.emplace_back(filter_origin(filter));
    }

    if (filter.minimum_bytes || filter.maximum_bytes) {
        parts.push_back(size_filter_text());
    }

    if (!bookmarks_only && !filter.excluded.empty()) {
        parts.push_back(community_messages().text("tui.model.hidden_types", {}, filter.excluded.size()));
    }

    string summary;

    for (const auto& part : parts) {
        if (!summary.empty()) {
            summary += "; ";
        }

        summary += part;
    }

    return summary;
}

vector<string> TuiModel::filter_details() const {
    ostringstream detail;
    detail << community_messages().text("tui.model.filter_name", {{"name", filter.name.empty() ? community_messages().text("tui.model.any_name") : filter.name}});
    detail << community_messages().text("tui.model.filter_id", {{"id", filter.identifier ? identifier_text(*filter.identifier) : community_messages().text("tui.model.any_id")}});
    detail << community_messages().text("tui.model.filter_direction", {{"direction", filter_direction(filter)}});
    detail << community_messages().text("tui.model.filter_source", {{"source", filter_origin(filter)}});
    detail << community_messages().text("tui.model.filter_size", {{"size", size_filter_text()}});
    detail << community_messages().text("tui.model.filter_hidden", {{"types", filter.excluded.empty() ? community_messages().text("tui.model.none") : exclusions_text()}});
    detail << community_messages().text("tui.model.filters_combine_all_conditions_must_match_only_the_displayed");
    const auto memory_key = bookmarks_only ? "tui.model.pin_memory" : "tui.model.history_memory_summary";
    detail << community_messages().text(memory_key, {{"packets", to_string(history.retained)}, {"bytes", to_string(history.retained_bytes)}});

    if (bookmarks_only) {
        detail << community_messages().text("tui.model.pins_are_not_saved_to_disk_and_expire_when");
    } else {
        detail << community_messages().text("tui.model.history_loss", {{"evicted", to_string(history.evicted)}, {"skipped", to_string(history.skipped)}});
    }

    detail << community_messages().text("tui.model.the_live_list_shows_at_most_100_packets_1");
    detail << community_messages().text("tui.model.c2s_means_client_to_server_s2c_means_server_to");
    detail << community_messages().text("tui.model.blank_name_id_size_or_hidden_types_input_clears");

    return wrap_terminal_lines(detail.str(), 4096);
}

string TuiModel::type_description(const PacketHistoryExclusion& type) const {
    const auto* current = session ? find_session(*session) : nullptr;
    string text = type.direction ? (*type.direction == PacketDirection::ClientToServer ? "c2s " : "s2c ") : "both ";
    text += identifier_text(type.identifier);

    if (current && current->protocol) {
        const MinecraftPacket packet{type.identifier, {}};

        if (type.direction) {
            text += " " + packet_name(packet, {*current->protocol, ProtocolState::Play, *type.direction});
        } else {
            text += community_messages().text("tui.model.c2s", {{"packetdirection_clienttoserver", packet_name(packet, {*current->protocol, ProtocolState::Play, PacketDirection::ClientToServer})}});
            text += community_messages().text("tui.model.s2c", {{"packetdirection_servertoclient", packet_name(packet, {*current->protocol, ProtocolState::Play, PacketDirection::ServerToClient})}});
        }
    }

    return text;
}

vector<TuiAction> TuiModel::packet_sections() const {
    return {
        {community_messages().text("tui.model.1_live"), '1', true, packet_view == TuiPacketView::Live},
        {community_messages().text("tui.model.2_hidden"), '2', true, packet_view == TuiPacketView::Hidden},
        {community_messages().text("tui.model.3_watchlist"), '3', true, packet_view == TuiPacketView::Watchlist},
        {community_messages().text("tui.model.4_catalog"), '4', true, packet_view == TuiPacketView::Catalog}
    };
}

TuiPage TuiModel::render_packet_types(size_t rows) const {
    const bool hidden = packet_view == TuiPacketView::Hidden;
    const auto& types = hidden ? filter.excluded : watches;
    TuiPage page;
    page.resizable = true;
    page.title = hidden ? community_messages().text("tui.model.packets_hidden_types") : community_messages().text("tui.model.packets_watchlist");
    page.status = connection_status();
    page.status.push_back(community_messages().text("tui.model.play_type_rules_shared_across_sessions_kept_until_this"));
    page.sections = packet_sections();
    page.primary.title = string(hidden ? community_messages().text("tui.model.hidden_types_2") : community_messages().text("tui.model.watched_types")) + " | " + to_string(types.size()) + "/32";
    page.primary.wrap = false;
    page.primary.selectable = !types.empty();

    if (!types.empty()) {
        page.primary.selected = selected_type;
    }

    for (size_t index = 0; index < types.size(); ++index) {
        page.primary.lines.push_back(string(index == selected_type ? "> " : "  ") + type_description(types[index]));
        const auto current = session ? find_session(*session) : nullptr;

        if (types[index].direction && current && current->protocol) {
            tui_highlight_packet(
                page.primary, index, packet_name({
                    types[index].identifier,
                    {}}, {*current->protocol,
                    ProtocolState::Play,
                    *types[index].direction
                }));
        }
    }

    if (types.empty()) {
        page.primary.lines = {hidden ? community_messages().text("tui.model.no_hidden_packet_types") : community_messages().text("tui.model.no_watched_packet_types")};
    }

    page.secondary.title = hidden ? community_messages().text("tui.model.hidden_type_controls") : community_messages().text("tui.model.watchlist_controls");
    string detail;

    if (selected_type < types.size()) {
        detail = community_messages().text("tui.model.summary", {{"types_selected_type", type_description(types[selected_type])}});
    }

    detail += hidden
                  ? community_messages().text("tui.model.these_types_are_excluded_from_live_only_this_is")
                  : community_messages().text("tui.model.select_a_type_and_press_enter_to_follow_its");
    detail +=
        community_messages().text("tui.model.x_edits_hidden_types_w_edits_watched_types_ids");
    page.secondary.lines = wrap_terminal_lines(detail, 4096);
    page.secondary.offset = detail_offset;
    page.stacked = true;

    page.message = message;
    page.shortcuts = {community_messages().text("tui.model.c2s_client_to_server_s2c_server_to_client_tab")};

    if (hidden) {
        page.actions = {
            {community_messages().text("tui.model.r_show_selected"), 'r', !types.empty()},
            {community_messages().text("tui.model.c_show_all"), 'c', !types.empty()},
            {community_messages().text("tui.model.x_edit_hidden"), 'x'}
        };
    } else {
        page.actions = {
            {community_messages().text("tui.model.enter_open_traffic"), '\r', !types.empty()},
            {community_messages().text("tui.model.r_remove_type"), 'r', !types.empty()},
            {community_messages().text("tui.model.c_clear_watchlist"), 'c', !types.empty()},
            {community_messages().text("tui.model.w_edit_watchlist"), 'W'}
        };
    }

    page.primary_rows = min({std::max(size_t{1}, types.size()), size_t{6}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

TuiPage TuiModel::render(size_t columns, size_t rows) const {
    if (!packet_list_visible()) {
        return render_packet_types(rows);
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.focused = true;
    page.primary.paused = paused && session && !bookmarks_only;
    page.sections = packet_sections();
    page.title = community_messages().text("tui.model.packets_following_live_traffic");

    if (bookmarks_only) {
        page.title = community_messages().text("tui.model.pinned_packets_temporary_session_snapshots");
    } else if (paused) {
        page.title = community_messages().text("tui.model.packets_view_paused_traffic_continues");
    }

    if (!session) {
        page.title = sessions.empty() ? community_messages().text("tui.model.packets_waiting_for_a_connection") : community_messages().text("tui.model.packets_choose_a_connection");
    }

    if (filters_visible) {
        page.title += community_messages().text("tui.model.display_filters");
    }

    if (!sessions.empty()) {
        page.status = connection_status();
    }

    const auto* current = session ? find_session(*session) : nullptr;
    page.status_tones.resize(page.status.size(), TuiTone::Muted);

    if (current && current->ready) {
        page.status_tones.front() = TuiTone::Value;
    }

    const auto summary = filter_summary();

    if (watch_traffic) {
        page.title = paused ? community_messages().text("tui.model.packets_watched_traffic_paused") : community_messages().text("tui.model.packets_following_watched_traffic");
        page.status.push_back(community_messages().text("tui.model.watching", {{"watches_selected_type", type_description(watches[selected_type])}}));
    } else if (!summary.empty()) {
        page.status.push_back(community_messages().text("tui.model.filters", {{"summary", summary}}));
    }

    page.primary.title = (bookmarks_only ? community_messages().text("tui.model.pinned_packets_shown_retained", {{"history_entries_count", to_string(history.entries.size())}, {"history_retained", to_string(history.retained)}}) : community_messages().text("tui.model.latest_packets_shown_retained", {{"history_entries_count", to_string(history.entries.size())}, {"history_retained", to_string(history.retained)}}));
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    page.primary.follow_selection = !paused;

    size_t sequence_width = 3;
    size_t identifier_width = 4;
    size_t size_width = 3;

    for (const auto& entry : history.entries) {
        sequence_width = std::max(sequence_width, to_string(entry.sequence).size());
        identifier_width = std::max(identifier_width, identifier_text(entry.packet.identifier).size());
        size_width = std::max(size_width, to_string(entry.packet.payload.size()).size());
    }

    const auto size_label = terminal_text(community_messages().text("tui.model.size"), size_width + 1);
    const auto size_label_columns = tui_character_column(size_label, size_label.size());
    page.primary.heading = "  " + string(sequence_width - 1, ' ') + '#' +
        tui_pad_columns(community_messages().text("tui.model.dir"), 5) +
        tui_pad_columns(community_messages().text("tui.model.id_2"), identifier_width) + ' ' +
        string(size_width + 1 - size_label_columns, ' ') + size_label + community_messages().text("tui.model.packet");

    for (size_t index = 0; index < history.entries.size(); ++index) {
        page.primary.lines.push_back(packet_row(history.entries[index], index == selected, sequence_width, identifier_width, size_width));
        const size_t direction_column = sequence_width + 3;
        const auto direction_tone = history.entries[index].context.direction == PacketDirection::ClientToServer ? TuiTone::Field : TuiTone::Type;
        page.primary.styles.push_back({{0, direction_column, TuiTone::Muted},
            {direction_column, 3, direction_tone},
            {direction_column + 4, identifier_width, TuiTone::Muted},
            {direction_column + identifier_width + 5, size_width + 1, TuiTone::Value}});

        if (index == selected) {
            page.primary.styles.back().push_back({0, 2, TuiTone::Accent});
        }

        tui_highlight_packet(page.primary, index, packet_name(history.entries[index].packet, history.entries[index].context));
    }

    if (history.entries.empty()) {
        string empty = community_messages().text("tui.model.no_play_packets_retained_yet");

        if (!current) {
            empty = community_messages().text("tui.model.no_active_minecraft_connection");
        } else if (bookmarks_only) {
            empty = community_messages().text("tui.model.no_matching_pins_pins_expire_with_their_connection");
        } else if (!current->inspecting) {
            empty = community_messages().text("tui.model.forward_only_connection_packet_inspection_unavailable");
        } else if (current->state != ProtocolState::Play) {
            empty = community_messages().text("tui.model.waiting_for_play_traffic");
        } else if (watch_traffic) {
            empty = community_messages().text("tui.model.no_retained_packets_for_this_watched_type");
        } else if (!summary.empty()) {
            empty = community_messages().text("tui.model.no_packets_match_these_display_filters");
        } else if (paused) {
            empty = community_messages().text("tui.model.paused_snapshot_is_empty_space_follows_live_traffic");
        }

        page.primary.lines = {std::move(empty)};
        page.primary.selected.reset();
        page.primary.selectable = false;
    }

    if (!session && sessions.size() > 1) {
        page.primary.title = community_messages().text("tui.model.available_connections_tab_to_choose");
        page.primary.lines.clear();
        page.primary.heading.clear();

        for (size_t index = 0; index < sessions.size(); ++index) {
            page.primary.lines.push_back(to_string(index + 1) + ". " + sessions[index].connection_label());
        }
    }

    page.stacked = columns < 110;
    page.primary_columns = columns * 55 / 100;

    if (sessions.empty() && !filters_visible && history.entries.empty()) {
        page.primary.heading.clear();
        page.primary.title = community_messages().text("tui.model.no_active_minecraft_connection");
        page.primary.lines = packet_details().lines;
        page.primary.wrap = true;
        page.primary.compact = true;
        page.resizable = false;
        page.stacked = false;
        page.message = message;
        page.actions = {{community_messages().text("tui.model.ctrl_f_filters"), TERMINAL_KEY_FILTERS}};
        return page;
    }

    if (filters_visible) {
        page.secondary.lines = filter_details();
    } else {
        page.secondary = packet_details();
    }

    page.secondary.title = filters_visible ? community_messages().text("tui.model.display_filters_2") : community_messages().text("tui.model.packet_details");
    page.secondary.offset = detail_offset;
    page.secondary.styles.resize(page.secondary.lines.size());

    if (!filters_visible) {
        for (auto& line : page.secondary.lines) {
            line = terminal_text(line, 4096);
        }
    }

    page.message = message;
    page.shortcuts = {bookmarks_only ? community_messages().text("tui.model.pins_expire_on_disconnect_arrows_select_details", {{"details_keys", "{ }"}}) : community_messages().text("tui.model.enter_double_click_inspects_arrows_select_details", {{"details_keys", "{ }"}})};

    const bool has_packet = !history.entries.empty();
    const bool pinned = has_packet && is_bookmarked(history.entries[selected].sequence);
    page.actions = {
        {community_messages().text("tui.model.n_new_draft"), 'n', has_packet},
        {community_messages().text("tui.model.u_bytes"), 'u', has_packet},
        {community_messages().text("tui.model.ctrl_f_filters"), TERMINAL_KEY_FILTERS},
        {pinned ? community_messages().text("tui.model.b_unpin") : community_messages().text("tui.model.b_pin"), 'b', has_packet},
        {bookmarks_only ? community_messages().text("tui.model.b_all_packets") : community_messages().text("tui.model.b_pinned"), 'B'},
        {community_messages().text("tui.model.h_hide_type"), 'h', has_packet},
        {community_messages().text("tui.model.w_watch_type"), 'w', has_packet}
    };

    if (!bookmarks_only) {
        page.actions.insert(page.actions.begin(), {paused ? community_messages().text("tui.model.space_follow_live") : community_messages().text("tui.model.space_pause"), ' '});
    }

    if (watch_traffic) {
        std::erase_if(page.actions, [](const TuiAction& action) {
            return action.key == TERMINAL_KEY_FILTERS || action.key == 'B';
        });
        page.actions.push_back({community_messages().text("tui.model.enter_inspect"), '\r', !history.entries.empty(), false, false, true});
        page.shortcuts = {community_messages().text("tui.model.arrows_select_details_esc_returns_to_watchlist", {{"details_keys", "{ }"}})};
    }

    if (filters_visible) {
        page.shortcuts.front() = community_messages().text("tui.model.filters_combine_only_this_list_changes_traffic_and_file");
        page.actions = {
            {community_messages().text("tui.model.name_4"), '/'},
            {community_messages().text("tui.model.f_packet_id"), 'f'},
            {community_messages().text("tui.model.d_direction"), 'd'},
            {community_messages().text("tui.model.o_source"), 'o'},
            {community_messages().text("tui.model.z_size_range"), 'z'},
            {community_messages().text("tui.model.x_hidden_types"), 'x'},
            {community_messages().text("tui.model.h_hide_selected_type"), 'h', !history.entries.empty()},
            {community_messages().text("tui.model.a_clear_filters"), 'a'},
            {community_messages().text("tui.model.ctrl_f_done"), TERMINAL_KEY_FILTERS}
        };
    }

    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size() + 1), size_t{8}, std::max(size_t{1}, panel_rows / 2)});

    return page;
}

}
