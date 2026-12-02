// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/CaptureBrowser.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using ftxui::Element;
using ftxui::Event;
using ftxui::flex;
using ftxui::Mouse;
using ftxui::Render;
using ftxui::Screen;
using ftxui::separator;
using ftxui::vbox;
using ftxui::Dimension::Fixed;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr size_t MAXIMUM_ANALYSIS_DISPLAY_LINES = 4096;
constexpr size_t CAPTURE_EVENT_PREFIX_CHARACTERS = 12;

const char* direction(PacketDirection value) {
    return value == PacketDirection::ClientToServer ? "c2s" : "s2c";
}

string phase_name(ProtocolState state) {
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

    return community_messages().text("tui.capturebrowser.unknown_phase");
}

}

string CaptureBrowser::render(size_t columns, size_t rows) {
    drawable = false;
    advance_search();

    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        list_viewports.cancel_drag();
        inspector.cancel_drag();

        return community_messages().text("tui.capturebrowser.m1tmc_offline_capture_resize_terminal_to_at_least_80x24");
    }

    columns = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);

    if (columns != render_columns || rows != render_rows) {
        inspector.cancel_drag();
        render_columns = columns;
        render_rows = rows;
        view_dirty = true;
    }

    if (view_dirty) {
        const size_t previous_rows = action_bar.rows(columns) + 1;
        displayed = page(columns, rows > previous_rows ? rows - previous_rows : 1);
        action_bar.set(displayed.actions);
        const size_t current_rows = action_bar.rows(columns) + 1;

        if (current_rows != previous_rows) {
            displayed = page(columns, rows > current_rows ? rows - current_rows : 1);
            action_bar.set(displayed.actions);
        }

        view_dirty = false;
    }

    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());
    list_viewports.remember(displayed.primary, areas.primary, "capture/primary");
    list_viewports.remember(displayed.secondary, areas.secondary, "capture/secondary");

    if (inspector.visible) {
        auto& panel = displayed.secondary.title.empty() ? displayed.primary : displayed.secondary;
        const auto& area = displayed.secondary.title.empty() ? areas.primary : areas.secondary;
        inspector.scroll_to(area.first_row);
        panel.offset = area.first_row;
    } else if (!displayed.secondary.title.empty()) {
        detail_offset = areas.secondary.first_row;
        displayed.secondary.offset = detail_offset;
    } else {
        detail_offset = areas.primary.first_row;
        displayed.primary.offset = detail_offset;
    }

    drawable = true;

    return screen.ToString();
}

Element CaptureBrowser::screen_view() {
    const size_t reserved = action_bar.rows(render_columns) + 1;
    const size_t content_rows = render_rows > reserved ? render_rows - reserved : 1;

    return vbox({tui_page_body(displayed, render_columns, content_rows, &areas) | flex, separator(), action_bar.render(render_columns)});
}

TuiPage CaptureBrowser::page(size_t columns, size_t rows) {
    const size_t width = columns;
    const bool packet_list = !detail_view && !help_view && !statistics_view && !comparison_view;

    if (inspector.visible) {
        return inspector.render(rows, width);
    }

    TuiPage page;
    page.title = community_messages().text("tui.capturebrowser.offline_capture_read_only");

    if (baseline) {
        page.title += community_messages().text("tui.capturebrowser.baseline_l", {{"baseline_line", to_string(baseline->line)}, {"baseline_variant", string(capture_payload_name(baseline->variant))}});
    }

    page.title += index.name();
    const char* index_key = "tui.capturebrowser.matches_records_2";

    if (index.limited() || index.stats().io_error) {
        index_key = index.stats().invalid ? "tui.capturebrowser.matches_records_incomplete_index_invalid_records_details" : "tui.capturebrowser.matches_records_incomplete_index";
    } else if (index.stats().invalid) {
        index_key = "tui.capturebrowser.matches_records_invalid_records_details";
    }

    page.status.push_back(community_messages().text(index_key, {
        {"matches_count", to_string(matches.size())},
        {"entries__count", to_string(index.entries().size())},
        {"stats_invalid", to_string(index.stats().invalid)}
    }));
    string filters;

    if (options.session) {
        const auto found = std::ranges::find(index.sessions(), *options.session);
        filters =
            found == index.sessions().end() ? community_messages().text("tui.capturebrowser.unavailable_recorded_connection") : community_messages().text("tui.capturebrowser.recorded_connection", {{"sessions_begin", to_string(found - index.sessions().begin() + 1)}});
    }

    if (options.direction) {
        filters += " | " + string(direction(*options.direction));
    }

    if (options.identifier) {
        filters += community_messages().text("tui.capturebrowser.id", {{"options_identifier", packet_id(*options.identifier)}});
    }

    if (!name_filter.empty()) {
        filters += community_messages().text("tui.capturebrowser.name", {{"name_filter", name_filter}});
    }

    if (options.event) {
        filters += " | " + options.event->substr(CAPTURE_EVENT_PREFIX_CHARACTERS);
    }

    if (options.sequence) {
        filters += community_messages().text("tui.capturebrowser.packet", {{"options_sequence", to_string(*options.sequence)}});
    }

    if (!hidden_types.empty()) {
        filters += community_messages().text("tui.capturebrowser.hidden_types", {}, hidden_types.size());
    }

    if (!filters.empty()) {
        page.status.push_back(community_messages().text("tui.capturebrowser.filters", {{"state", filters.starts_with(" | ") ? filters.substr(3) : filters}}));
    }

    if (options.hex) {
        page.status.push_back(community_messages().text("tui.capturebrowser.hex_b_checked_unavailable_read_errors", {{"options_payload_selection", string(capture_payload_name(options.payload_selection))}, {"hex_bytes_count", to_string(options.hex->bytes.size())}, {"search_position", to_string(search_position)}, {"candidates_count", to_string(candidates.size())}, {"search_unavailable", to_string(search_unavailable)}, {"search_errors", to_string(search_errors)}, {"search_status", search_status()}}));
    }

    vector<string> content = details;

    if (packet_list && current && !matches.empty()) {
        const auto& entry = index.entries()[matches[selected]];
        const auto* selected_payload = payload();
        string name = community_messages().text("tui.capturebrowser.no_packet_payload");

        if (selected_payload) {
            name = payload_variant == CapturePayloadSelection::Original ? indexed_name(entry) : packet_name({selected_payload->identifier, {}}, current->context);
        }
        content = {
            community_messages().text("tui.capturebrowser.protocol", {{"name", name}, {"context_state", phase_name(current->context.state)}, {"context_protocol_version", to_string(current->context.protocol_version)}}),
            community_messages().text("tui.capturebrowser.recorded_connection_packet", {{"entry_session", to_string(entry.session + 1)}, {"current_sequence", to_string(current->sequence)}, {"context_direction", direction(current->context.direction)}}),
            entry.timestamp_unix_us <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ? tui_timestamp(static_cast<std::int64_t>(entry.timestamp_unix_us)) : community_messages().text("tui.capturebrowser.timestamp_outside_display_range"),
            community_messages().text("tui.capturebrowser.event", {{"substr_capture_event_prefix_characters", string(CaptureIndex::event_name(entry.event).substr(CAPTURE_EVENT_PREFIX_CHARACTERS))}})
        };

        if (selected_payload) {
            content.push_back((selected_payload->payload ? community_messages().text("tui.capturebrowser.payload_bytes_full_bytes_retained", {{"selected_payload_payload_size", to_string(selected_payload->payload_size)}}) : community_messages().text("tui.capturebrowser.payload_bytes_metadata_only_bytes_unavailable", {{"selected_payload_payload_size", to_string(selected_payload->payload_size)}})));
        }

        if (current->event == "play_packet_delivery" || current->event == "play_packet_interception_delivery") {
            content.push_back(entry.written ? community_messages().text("tui.capturebrowser.written_to_socket") : community_messages().text("tui.capturebrowser.socket_write_not_confirmed_open_delivery_details_for_more"));
        }

        if (options.hex && !details.empty() && details.front().starts_with(community_messages().text("tui.capturebrowser.hex_match"))) {
            content.push_back(details.front());
        }

        if (current->fields.value("dropped_events_before", std::uint64_t{0})) {
            content.push_back(community_messages().text("tui.capturebrowser.capture_reports_dropped_events_before_this_record_coverage_is"));
        }

        content.push_back(community_messages().text("tui.capturebrowser.enter_complete_record_and_provenance_u_bytes_b_baseline"));
    }

    if (comparison_view) {
        content = comparison;

        if (content.empty()) {
            content.push_back(community_messages().text("tui.capturebrowser.no_readable_packet_selected_for_comparison"));
        }
    } else if (statistics_view) {
        content = analysis.lines(0, MAXIMUM_ANALYSIS_DISPLAY_LINES);
        content.insert( content.begin(), (searching || search_cancelled || search_errors ? community_messages().text("tui.capturebrowser.statistics_matching_indexed_records_partial_search") : community_messages().text("tui.capturebrowser.statistics_matching_indexed_records_2")));

        if (analysis.incomplete()) {
            content.insert(content.begin() + 1, community_messages().text("tui.capturebrowser.analysis_group_counter_limit_reached_see_the_table_footer"));
        }

        if (index.limited() || index.stats().invalid || index.stats().io_error) {
            content.insert(content.begin() + 1, community_messages().text("tui.capturebrowser.capture_has_invalid_unindexed_records_these_statistics_cover_the"));
        }
    }

    if (help_view) {
        content = {
            community_messages().text("tui.capturebrowser.offline_capture_no_sockets_agent_minecraft_session_or_send"),
            community_messages().text("tui.capturebrowser.o_opens_another_file_r_reloads_appended_changed_data"),
            community_messages().text("tui.capturebrowser.arrows_j_k_select_pgup_pgdn_page_enter_toggles"),
            community_messages().text("tui.capturebrowser.mouse_click_rows_to_select_wheel_scrolls_the_pane"),
            community_messages().text("tui.capturebrowser.scroll_details_including_byte_interpretations_and_packed_bit_masks", {{"details_keys", "{ / }"}}),
            community_messages().text("tui.capturebrowser.scroll_details_esc_cancels_input_first_otherwise_returns_to"),
            community_messages().text("tui.capturebrowser.tab_chooses_a_recorded_connection_or_all_d_direction"),
            community_messages().text("tui.capturebrowser.f_filters_packet_id_decimal_or_0xhex_searches_original"),
            community_messages().text("tui.capturebrowser.id_filters_match_original_result_replacement_ids_filters_combine"),
            community_messages().text("tui.capturebrowser.h_hides_selected_original_id_for_its_version_direction"),
            community_messages().text("tui.capturebrowser.a_clears_every_filter_blank_input_clears_that_filter"),
            community_messages().text("tui.capturebrowser.i_opens_packet_statistics_for_current_matches_including_metadata"),
            community_messages().text("tui.capturebrowser.p_searches_hexadecimal_byte_pairs_e_g_00_05"),
            community_messages().text("tui.capturebrowser.w_cycles_hex_search_scope_any_original_result_replacement"),
            community_messages().text("tui.capturebrowser.search_scans_in_batches_unavailable_bytes_and_read_errors"),
            community_messages().text("tui.capturebrowser.esc_stops_a_running_search_partial_results_remain_clearly"),
            community_messages().text("tui.capturebrowser.search_excludes_packet_ids_framing_and_reports_the_first"),
            community_messages().text("tui.capturebrowser.v_chooses_original_result_replacement_bytes_u_opens_the"),
            community_messages().text("tui.capturebrowser.b_pins_the_chosen_variant_as_a_baseline_snapshot"),
            community_messages().text("tui.capturebrowser.c_compares_baseline_vs_selection_v_also_changes_the"),
            community_messages().text("tui.capturebrowser.the_baseline_survives_filters_and_session_switches_b_replaces"),
            community_messages().text("tui.capturebrowser.comparison_byte_offsets_are_positional_not_insertion_deletion_alignment"),
            community_messages().text("tui.capturebrowser.named_fields_are_compared_only_for_matching_context_id"),
            community_messages().text("tui.capturebrowser.byte_inspector_arrows_hjkl_move_selection_length_t_toggles"),
            community_messages().text("tui.capturebrowser.byte_inspector_f_selects_decoded_fields_n_p_cycles"),
            community_messages().text("tui.capturebrowser.xx_highlights_full_bytes_highlights_packed_bits_with_exact_2", {{"packed_bits", "{xx}"}}),
            community_messages().text("tui.capturebrowser.bytes_above_64_kib_remain_decodable_but_cannot_open"),
            community_messages().text("tui.capturebrowser.metadata_captures_have_no_recoverable_bytes_lifecycle_records_may"),
            community_messages().text("tui.capturebrowser.socket_write_receipts_do_not_confirm_minecraft_acceptance"),
            community_messages().text("tui.capturebrowser.the_file_is_a_snapshot_reload_to_see_newly"),
            community_messages().text("tui.capturebrowser.invalid_records_are_skipped_and_counted_index_cap_250000"),
            community_messages().text("tui.capturebrowser.capture_filters_and_event_loss_can_leave_gaps_this"),
            community_messages().text("tui.capturebrowser.q_or_ctrl_c_exits_the_browser_the_capture"),
            community_messages().text("tui.capturebrowser.read_diagnostics_first_10_invalid_records")
        };

        if (index.problems().empty()) {
            content.push_back(community_messages().text("tui.capturebrowser.none"));
        } else {
            content.insert(content.end(), index.problems().begin(), index.problems().end());
        }
    }

    page.stacked = width < 110;
    page.primary.title = community_messages().text("tui.capturebrowser.recorded_packets");
    page.primary.wrap = false;
    page.message = message;
    page.shortcuts = {community_messages().text("tui.capturebrowser.arrows_select_details_tab_recorded_connection_esc_back", {{"details_keys", "{ }"}})};
    page.actions = {
        {community_messages().text("tui.capturebrowser.enter_details"), '\r'},
        {community_messages().text("tui.model.u_bytes"), 'u'},
        {community_messages().text("tui.model.name_4"), '/'},
        {community_messages().text("tui.capturebrowser.f_id"), 'f'},
        {community_messages().text("tui.capturebrowser.p_find_bytes"), 'p'},
        {community_messages().text("tui.capturebrowser.i_statistics"), 'i'},
        {community_messages().text("tui.workspace.help"), '?'}
    };

    if (packet_list) {
        page.actions.push_back({community_messages().text("tui.capturebrowser.v_packet_variant"), 'v', current && (current->result || current->replacement)});
        page.actions.push_back({community_messages().text("tui.capturebrowser.b_pin_baseline"), 'b', payload() != nullptr});
        page.actions.push_back({community_messages().text("tui.byteinspector.c_compare"), 'c', baseline.has_value()});

        if (!filters.empty() || options.hex) {
            page.actions.push_back({community_messages().text("tui.model.a_clear_filters"), 'a'});
        }
    }

    if (editing != Input::None) {
        const string label = input_label() + ": ";
        const size_t available = width > tui_character_column(label, label.size()) + 1 ? width - tui_character_column(label, label.size()) - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.shortcuts = {community_messages().text("tui.workspace.enter_apply_ctrl_u_clear_esc_cancel")};
        page.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    }

    if (packet_list) {
        const size_t visible = page.stacked ? min(size_t{4}, std::max(size_t{1}, tui_panel_rows(page, rows) / 3)) : tui_panel_rows(page, rows);
        page.primary_rows = visible;
        page.primary.selected = selected;
        page.primary.selectable = true;
        page.primary.total_rows = matches.size();
        list_viewports.apply(page.primary, "capture/primary");
        const size_t first = tui_list_first_row(page.primary, visible, matches.size());
        page.primary.line_offset = first;

        for (size_t row = first; row < matches.size() && row - first < visible; ++row) {
            const auto& entry = index.entries()[matches[row]];
            page.primary.lines.push_back("#" + to_string(entry.sequence) + ' ' + direction(entry.context.direction) + ' ' + packet_id(entry.identifier) + ' ' + indexed_name(entry) + ' ' + to_string(entry.payload_size) + "B " + (entry.has_payload ? "full " : "no-bytes ") + string(CaptureIndex::event_name(entry.event).substr(CAPTURE_EVENT_PREFIX_CHARACTERS)) + (index.sessions().size() > 1 && !options.session ? community_messages().text("tui.capturebrowser.recorded_connection_2", {{"entry_session", to_string(entry.session + 1)}}) : ""));
        }

        if (matches.empty()) {
            if (index.entries().empty()) {
                page.primary.lines = {community_messages().text("tui.capturebrowser.no_valid_packet_records_were_indexed")};
                content = {
                    index.stats().lines == 0 ? community_messages().text("tui.capturebrowser.this_capture_file_is_empty") : community_messages().text("tui.capturebrowser.no_supported_capture_records_were_found_use_help_for"),
                    community_messages().text("tui.capturebrowser.choose_a_m1tmc_jsonl_capture_with_one_packet_event"),
                    community_messages().text("tui.capturebrowser.metadata_captures_can_be_browsed_they_do_not_contain")
                };
            } else {
                page.primary.lines = {community_messages().text("tui.capturebrowser.no_matching_indexed_records_a_clears_filters")};
                content = {community_messages().text("tui.capturebrowser.no_records_match_the_current_session_event_and_packet"), community_messages().text("tui.capturebrowser.a_clears_all_filters_o_chooses_another_capture_file")};
            }

            page.primary.selectable = false;
        }

        page.secondary.title = community_messages().text("tui.capturebrowser.selected_packet", {{"capture_payload_name_payload_variant", string(capture_payload_name(payload_variant))}});
        page.secondary.lines = content;
        page.secondary.offset = detail_offset;
        page.primary_columns = width / 3;
    } else {
        page.primary.title = community_messages().text("tui.capturebrowser.capture_details");
        page.primary.lines = content;
        page.primary.wrap = true;
        page.primary.selected.reset();
        page.primary.offset = detail_offset;
    }

    if (!packet_list) {
        page.actions = {
            {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE},
            {community_messages().text("tui.model.u_bytes"), 'u'},
            {community_messages().text("tui.capturebrowser.v_variant"), 'v'},
            {community_messages().text("tui.capturebrowser.b_baseline"), 'b'},
            {community_messages().text("tui.byteinspector.c_compare"), 'c'},
            {community_messages().text("tui.capturebrowser.i_statistics"), 'i'},
            {community_messages().text("tui.workspace.help"), '?'}
        };

        if (help_view) {
            page.actions = {{community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}, {community_messages().text("tui.workspace.close_help"), '?'}};
        }

        if (editing != Input::None) {
            page.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
        }
    }

    if (matches.empty()) {
        for (auto& action : page.actions) {
            if (action.key == '\r' || action.key == 'u' || action.key == 'b' || action.key == 'c' || action.key == 'v') {
                action.enabled = editing != Input::None;
            }
        }
    }

    if (editing == Input::None) {
        if (files.open) {
            page.actions.push_back({community_messages().text("tui.capturebrowser.o_open_capture"), 'O'});
        }

        if (files.reload) {
            page.actions.push_back({community_messages().text("tui.capturebrowser.r_reload_capture"), 'r'});
        }

        if (files.home) {
            page.shortcuts.back() = community_messages().text("tui.capturebrowser.arrows_select_details_f10_home_q_close_capture", {{"details_keys", "{ }"}});
        }
    }

    return page;
}

string CaptureBrowser::input_label() const {
    if (editing == Input::Name) {
        return community_messages().text("tui.workspace.name_contains");
    }

    if (editing == Input::Hex) {
        return community_messages().text("tui.capturebrowser.hex_bytes");
    }

    return community_messages().text("tui.workspace.packet_id");
}

string CaptureBrowser::search_status() const {
    if (searching) {
        return community_messages().text("tui.capturebrowser.searching_esc_stops");
    }

    if (search_cancelled) {
        return community_messages().text("tui.capturebrowser.cancelled_partial");
    }

    if (search_errors) {
        return community_messages().text("tui.capturebrowser.incomplete");
    }

    return community_messages().text("tui.capturebrowser.complete");
}

void CaptureBrowser::scroll_details(int amount) {
    if (editing != Input::None) {
        return;
    }

    const auto& area = displayed.secondary.title.empty() ? areas.primary : areas.secondary;
    const size_t offset = area.scroll_offset(amount);

    if (inspector.visible) {
        inspector.scroll_to(offset);
    } else {
        detail_offset = offset;
    }

    view_dirty = true;
}

void CaptureBrowser::mouse(string_view sequence) {
    if (!drawable) {
        return;
    }

    auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows);

    if (!mouse) {
        list_viewports.cancel_drag();
        inspector.cancel_drag();

        return;
    }

    if (inspector.mouse(areas, *mouse)) {
        view_dirty = true;

        return;
    }

    if (
        !view_dirty &&
        inspector.visible &&
        mouse->button == Mouse::Left &&
        mouse->motion == Mouse::Pressed &&
        !mouse->meta &&
        !mouse->control &&
        inspector.select_at(displayed, areas, mouse->x, mouse->y, mouse->shift)
    ) {
        view_dirty = true;

        return;
    }

    if (
        editing == Input::None &&
        (list_viewports.mouse(displayed.primary, areas.primary, *mouse, "capture/primary") || list_viewports.mouse(displayed.secondary, areas.secondary, *mouse, "capture/secondary"))
    ) {
        view_dirty = true;

        return;
    }

    if (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown) {
        if (mouse->motion != Mouse::Pressed || editing != Input::None || view_dirty) {
            return;
        }

        const int amount = mouse->button == Mouse::WheelUp ? -1 : 1;

        if (areas.secondary.box.Contain(mouse->x, mouse->y) && areas.secondary.visible_rows > 0) {
            scroll_details(amount);
        } else if ((areas.primary.box.Contain(mouse->x, mouse->y) || (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse->x, mouse->y))) && areas.primary.visible_rows > 0) {
            if (displayed.primary.wrap && !displayed.primary.selectable) {
                scroll_details(amount);
            } else if (tui_selectable_list(displayed.primary)) {
                list_viewports.scroll_to(displayed.primary, areas.primary.scroll_offset(amount), "capture/primary");
                view_dirty = true;
            } else {
                navigate(amount);
            }
        }

        return;
    }

    if (
        mouse->button == Mouse::Left &&
        mouse->motion == Mouse::Pressed &&
        editing == Input::None &&
        !view_dirty &&
        displayed.primary.selectable &&
        displayed.primary.selected
    ) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);

        if (row) {
            navigate(static_cast<int>(*row) - static_cast<int>(*displayed.primary.selected));

            return;
        }
    }

    root->OnEvent(Event::Mouse(sequence, *mouse));
}

string CaptureBrowser::packet_id(std::int32_t id) {
    std::ostringstream output;
    output << "0x" << std::hex << id;

    return output.str();
}

string CaptureBrowser::indexed_name(const CaptureIndexEntry& entry) {
    const auto name = packet_name({entry.identifier, {}}, entry.context);

    return name == "unknown" && !entry.name.empty() ? entry.name : name;
}

}
