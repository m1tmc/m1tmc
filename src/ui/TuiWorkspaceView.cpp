// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include "ui/localization/Localization.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace m1tmc {

using ftxui::Button;
using ftxui::dim;
using ftxui::Element;
using ftxui::flex;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::separator;
using ftxui::vbox;
using ftxui::Container::Horizontal;
using ftxui::Container::Vertical;
using std::array;
using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

string TuiWorkspace::layout_key(bool byte_view) const {
    if (byte_view) {
        return string(tui_layout_key(TuiLayoutView::Bytes));
    }

    if (page == Page::Packets) {
        if (model.packet_view == TuiPacketView::Catalog) {
            return string(tui_layout_key(TuiLayoutView::Catalog));
        }

        if (model.packet_view == TuiPacketView::Hidden) {
            return string(tui_layout_key(TuiLayoutView::Hidden));
        }

        if (model.packet_view == TuiPacketView::Watchlist) {
            return model.packet_list_visible() ? string(tui_layout_key(TuiLayoutView::Watched)) : string(tui_layout_key(TuiLayoutView::Watchlist));
        }

        if (model.bookmarks_only) {
            return string(tui_layout_key(TuiLayoutView::Pins));
        }

        return model.filters_visible ? string(tui_layout_key(TuiLayoutView::Filters)) : string(tui_layout_key(TuiLayoutView::Packets));
    }

    constexpr array<TuiLayoutView, 9> views{
        TuiLayoutView::Packets,
        TuiLayoutView::Repeater,
        TuiLayoutView::Interception,
        TuiLayoutView::Entities,
        TuiLayoutView::Server,
        TuiLayoutView::Scripts,
        TuiLayoutView::Runs,
        TuiLayoutView::Status,
        TuiLayoutView::Logs
    };

    return string(tui_layout_key(views[static_cast<size_t>(page)]));
}

string TuiWorkspace::list_context(bool secondary) const {
    return std::to_string(static_cast<size_t>(page)) + (help ? "/help/" + to_string(help_section) : "") + (secondary ? "/secondary" : "/primary");
}

bool TuiWorkspace::packet_colors_enabled() const {
    const char* no_color = std::getenv("NO_COLOR");

    return preferences.packet_colors && (!no_color || !*no_color);
}

void TuiWorkspace::apply_preferences(TuiPage& result, size_t columns, size_t rows) const {
    result.primary.packet_colors = packet_colors_enabled();
    result.resizable = result.resizable &&
        !help &&
        (!input_active() || result.byte_inspector) &&
        (!packet_testing.visible || result.byte_inspector) &&
        !result.primary.text_area &&
        !result.secondary.title.empty();

    if (result.byte_inspector) {
        return;
    }

    if (!result.resizable) {
        return;
    }

    const auto found = preferences.panes.find(layout_key(result.byte_inspector));

    if (found == preferences.panes.end()) {
        return;
    }

    const auto& size = found->second;

    if (result.stacked && size.height_percent) {
        const auto body_rows = rows + (result.action_toolbar ? result.shortcuts.size() : 0);
        result.primary_rows = std::max(size_t{1}, tui_panel_rows(result, body_rows) * *size.height_percent / 100);
    } else if (!result.stacked && size.width_percent) {
        result.primary_columns = columns * *size.width_percent / 100;
    }
}

TuiPage TuiWorkspace::render_info(size_t, size_t) {
    TuiPage page_view;
    page_view.title = help ? community_messages().text("tui.workspace.help_current_workspace") : community_messages().text("tui.workspace.status_application_and_selected_connection");
    page_view.primary.title = status_diagnostics ? community_messages().text("tui.workspace.technical_details") : community_messages().text("tui.workspace.operational_summary");

    if (help) {
        if (help_section == 0) {
            page_view.primary.title = community_messages().text("tui.workspace.essentials");
        } else if (help_section == 1) {
            page_view.primary.title = community_messages().text("tui.workspace.workflow");
        } else {
            page_view.primary.title = community_messages().text("tui.workspace.reference");
        }
    }

    page_view.investigation = !help;
    page_view.primary.lines = help ? help_lines() : vector<string>{community_messages().text("tui.workspace.application_and_listener")};

    if (!help) {
        vector<ConnectionStatusLine> extra;

        if (status) {
            extra = status();
        } else {
            extra.push_back({community_messages().text("tui.workspace.listener_state_unavailable")});
            extra.push_back({community_messages().text("tui.workspace.capture_off")});
        }

        vector<bool> failed(page_view.primary.lines.size(), false);

        for (const auto& line : extra) {
            if (!line.diagnostic || status_diagnostics) {
                page_view.primary.lines.push_back(line.text);
                failed.push_back(line.failed);
            }
        }

        page_view.primary.lines.push_back(community_messages().text("tui.workspace.minecraft_sessions_active", {{"model_sessions_count", to_string(model.sessions.size())}}));
        page_view.primary.lines.push_back("");
        const auto selected = status_diagnostics ? model.status_lines() : model.operational_status();
        page_view.primary.lines.insert(page_view.primary.lines.end(), selected.begin(), selected.end());

        size_t row = 0;

        for (const auto& line : page_view.primary.lines) {
            const auto separator = line.find(": ");
            vector<TuiStyledRange> styles;

            if (separator != string::npos) {
                styles.push_back({0, separator, TuiTone::Muted});
            }

            if (row < failed.size() && failed[row]) {
                styles = {{0, line.size(), TuiTone::Error}};
            }

            page_view.primary.styles.push_back(std::move(styles));
            ++row;
        }
    }

    page_view.primary.offset = info_offset;
    page_view.shortcuts = {community_messages().text("tui.workspace.up_down_scroll_pgup_pgdn_page_tab_connection_esc")};
    page_view.actions = {{community_messages().text("tui.workspace.help"), '?'}};

    if (!help) {
        page_view.sections = {{community_messages().text("tui.workspace.1_summary"), '1', true, !status_diagnostics}, {community_messages().text("tui.workspace.2_details"), '2', true, status_diagnostics}};
        page_view.actions.push_back({status_diagnostics ? community_messages().text("tui.workspace.d_summary") : community_messages().text("tui.workspace.d_diagnostics"), 'd'});
        page_view.actions.push_back({community_messages().text("tui.workspace.i_packets"), 'i'});
    }

    if (help) {
        page_view.shortcuts = {community_messages().text("tui.workspace.arrows_wheel_scroll_tab_help_section_esc_returns_to")};
        page_view.sections = {
            {community_messages().text("tui.workspace.1_essentials"), '1', true, help_section == 0},
            {community_messages().text("tui.workspace.2_workflow"), '2', true, help_section == 1},
            {community_messages().text("tui.workspace.3_reference"), '3', true, help_section == 2}
        };
        page_view.actions.front().label = community_messages().text("tui.workspace.close_help");

        if (!packet_testing.visible || byte_inspector_visible()) {
            page_view.actions.push_back({community_messages().text("tui.workspace.ctrl_l_layout"), TERMINAL_KEY_LAYOUT});
        }
    }

    return page_view;
}

TuiPage TuiWorkspace::active_view(size_t rows, size_t columns) {
    TuiPage result;
    const auto found_byte_pane = preferences.panes.find(string(tui_layout_key(TuiLayoutView::Bytes)));
    const auto byte_pane = found_byte_pane == preferences.panes.end() ? TuiPaneSize{} : found_byte_pane->second;

    if (help || page == Page::Status) {
        result = render_info(rows, columns);
    } else if (packet_testing.visible) {
        result = packet_testing.render(rows, columns, byte_pane, true);
    } else if (inspector.visible) {
        result = inspector.render(rows, columns, byte_pane, true);
    } else {
        switch (page) {
            case Page::Packets:
                if (model.packet_view == TuiPacketView::Catalog) {
                    result = catalog.render(columns, rows, model.connection_status());
                    result.sections = model.packet_sections();
                } else {
                    result = model.render(columns, rows);
                }

                break;
            case Page::Repeater:
                result = repeater.render(rows, columns, model.connection_status());

                if (
                    !repeater.inspection_packet() &&
                    model.session &&
                    model.packet_list_visible() &&
                    !model.history.entries.empty()
                ) {
                    result.actions.insert(result.actions.begin(), {community_messages().text("tui.workspace.n_draft_selected_packet"), 'n'});
                }

                break;
            case Page::Intercept:
                result = intercept.render(rows, columns);
                break;
            case Page::Scripts:
                result = scripts.render(rows, columns);
                break;
            case Page::Entities: {
                const size_t connection_rows = entities.inspecting_bytes() ? model.connection_status().size() : 0;
                const size_t entity_rows = rows > connection_rows ? rows - connection_rows : 1;
                result = entities.render(entity_rows, columns, byte_pane, true);
                break;
            }

            case Page::Server:
                result = fingerprint.render(rows, columns, byte_pane, true);
                break;
            case Page::TestResults:
                result = test_results.render(rows, columns, byte_pane, true);
                break;
            case Page::Logs:
                result = log_view.render(rows, logs, columns);
                break;
            case Page::Status:
                break;
        }

        if ((page == Page::Scripts && model.session) || page == Page::Intercept || page == Page::Entities) {
            const auto connection = model.connection_status();
            result.status.insert(result.status.begin(), connection.begin(), connection.end());

            if (!result.status_tones.empty()) {
                result.status_tones.insert(result.status_tones.begin(), connection.size(), TuiTone::Muted);
            }
        }
    }

    if (filter_kind) {
        string label = community_messages().text("tui.workspace.packet_id");

        if (filter_kind == 'L') {
            label = community_messages().text("tui.workspace.log_search");
        } else if (filter_kind == 'C') {
            label = community_messages().text("tui.workspace.catalog_search");
        } else if (filter_kind == 'p') {
            label = community_messages().text("tui.workspace.catalog_protocol");
        } else if (filter_kind == '/') {
            label = community_messages().text("tui.workspace.name_contains");
        } else if (filter_kind == 'z') {
            label = community_messages().text("tui.workspace.bytes_min_max");
        } else if (filter_kind == 'x') {
            label = community_messages().text("tui.workspace.hide_play_ids");
        } else if (filter_kind == 'W') {
            label = community_messages().text("tui.workspace.watch_play_ids");
        }

        const string prefix = label + ": ";
        const size_t available = columns > prefix.size() + 1 ? columns - prefix.size() - 1 : 0;
        result.prompt = prefix + tui_text_tail(filter_text, available) + '_';
        result.shortcuts = {community_messages().text("tui.workspace.enter_apply_ctrl_u_clear_esc_cancel")};
        result.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
        result.sections.clear();
    }

    const bool layout_available = !help && !input_active() && (!packet_testing.visible || result.byte_inspector);

    if (layout_controls && layout_available) {
        result.title += community_messages().text("tui.workspace.layout_controls");
        result.sections.clear();
        result.actions = {
            {community_messages().text("tui.workspace.r_reset_pane_sizes"), 'r', result.resizable && !result.secondary.title.empty()},
            {packet_colors_enabled() ? community_messages().text("tui.workspace.c_packet_colors_on") : community_messages().text("tui.workspace.c_packet_colors_off"), 'c'},
            {community_messages().text("tui.workspace.ctrl_l_done"), TERMINAL_KEY_LAYOUT}
        };
        result.shortcuts = {
            community_messages().text("tui.workspace.drag_the_pane_border_release_saves_esc_cancels_an"),
            community_messages().text("tui.workspace.movement_faded_cyan_entities_vintage_red_inventory_sage_chat"),
            community_messages().text("tui.workspace.connection_gray_no_color_disables_packet_colors_esc_closes")
        };
    }

    if (!help && !notice.empty()) {
        result.message = notice;
    }

    const auto held = intercept.summary();

    if (!help && page != Page::Intercept && !held.empty()) {
        result.status.insert(result.status.begin(), held);

        if (!result.status_tones.empty()) {
            result.status_tones.insert(result.status_tones.begin(), TuiTone::Modified);
        }
    }

    if (!help && !input_active() && page != Page::Status) {
        result.actions.push_back({community_messages().text("tui.workspace.help"), '?'});
    }

    if (!context_actions(result).empty()) {
        result.actions.push_back({community_messages().text("tui.workspace.shift_f10_actions"), TERMINAL_KEY_ACTIONS});
    }

    for (auto& hint : result.shortcuts) {
        string remaining;
        size_t beginning = 0;

        while (beginning < hint.size()) {
            const auto end = hint.find(" | ", beginning);
            const auto part = hint.substr(beginning, end == string::npos ? string::npos : end - beginning);
            const bool redundant = std::ranges::any_of(result.actions, [&part](const TuiAction& action) {
                return action.label == part;
            });

            if (!redundant) {
                if (!remaining.empty()) {
                    remaining += " | ";
                }

                remaining += part;
            }

            if (end == string::npos) {
                break;
            }

            beginning = end + 3;
        }

        hint = std::move(remaining);
    }

    std::erase(result.shortcuts, string{});
    result.action_toolbar = true;

    if (
        !help &&
        !input_active() &&
        !result.actions.empty() &&
        !result.action_focus_hint
    ) {
        if (result.shortcuts.empty()) {
            result.shortcuts.push_back(community_messages().text("tui.workspace.shift_tab_actions"));
        } else {
            result.shortcuts.front().insert(0, community_messages().text("tui.workspace.shift_tab_actions_2"));
        }
    }

    if (!input_active() && tui_selectable_list(result.primary)) {
        result.primary.double_click_opens = result.primary.double_click_opens || std::ranges::any_of(result.actions, [](const TuiAction& action) {
            return action.key == '\r' && action.enabled;
        });

        if (page == Page::Packets && model.packet_list_visible() && model.packet_view != TuiPacketView::Catalog) {
            result.primary.double_click_opens = true;
        }
    }

    apply_preferences(result, columns, rows);

    return result;
}

void TuiWorkspace::build_controls() {
    const array<string, 9> labels{
        community_messages().text("tui.workspace.f1_packets"),
        community_messages().text("tui.workspace.f2_repeater"),
        community_messages().text("tui.workspace.f3_intercept"),
        community_messages().text("tui.workspace.f4_entities"),
        community_messages().text("tui.workspace.f5_server"),
        community_messages().text("tui.workspace.f6_scripts"),
        community_messages().text("tui.workspace.f7_runs"),
        community_messages().text("tui.workspace.f8_status"),
        community_messages().text("tui.workspace.f9_logs")
    };

    for (size_t index = 0; index < labels.size(); ++index) {
        navigation_labels.push_back(string(labels[index]));
        auto style = tui_button_style();
        style.transform = [this, index](const ftxui::EntryState& state) {
            return tui_button_label(state, static_cast<size_t>(page) == index);
        };
        navigation_buttons.push_back(Button(string(labels[index]), [this, index] { select_page(static_cast<Page>(index)); }, style));
    }

    navigation_controls = Horizontal(navigation_buttons);
    auto controls = Vertical({navigation_controls, section_bar.component(), action_bar.component()});
    root = Renderer(controls, [this] {
        return screen_view();
    });
}

Element TuiWorkspace::screen_view() {
    const size_t navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);
    const size_t action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
    const size_t reserved = navigation_rows + action_rows;
    const size_t content_rows = render_rows > reserved ? render_rows - reserved : 1;
    auto sections = section_bar.render(render_columns);
    auto context_actions = displayed.sections_after_status ? sections : nullptr;
    auto body = displayed.action_toolbar ? displayed : TuiPage{};

    if (displayed.action_toolbar) {
        body.shortcuts.clear();
    }

    ftxui::Elements contents{tui_button_rows(navigation_buttons, navigation_labels, render_columns), separator() | dim,
        displayed.sections_after_status ? ftxui::emptyElement() : sections,
        tui_page_body(displayed.action_toolbar ? body : displayed, render_columns, content_rows, &areas, context_actions) | flex, separator() | dim, action_bar.render(render_columns)};

    if (displayed.action_toolbar) {
        for (const auto& shortcut : displayed.shortcuts) {
            contents.push_back(ftxui::text(terminal_text(shortcut, render_columns)) | color(tui_tone_color(TuiTone::Muted)));
        }
    }

    return context_menu.render(tui_shell(vbox(contents)), render_columns, render_rows);
}

string TuiWorkspace::render(size_t columns, size_t rows, size_t top_rows) {
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        drawable = false;
        context_menu.close();
        menu_binding.reset();
        cancel_drag();
        file_click.reset();
        return community_messages().text("tui.workspace.m1tmc_terminal_must_be_at_least_80_columns_x");
    }

    columns = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);

    if (top_rows >= rows) {
        drawable = false;
        cancel_drag();
        file_click.reset();
        return community_messages().text("tui.workspace.resize_the_terminal_to_show_the_workbench");
    }

    rows -= top_rows;

    if (drawable && !view_dirty && !rendered_frame.empty() && render_columns == columns && render_rows == rows) {
        return rendered_frame;
    }

    if (render_columns != columns || render_rows != rows) {
        context_menu.close();
        menu_binding.reset();
        cancel_drag();
        file_click.reset();
        view_dirty = true;
        render_columns = columns;
        render_rows = rows;
    }

    if (view_dirty) {
        const size_t navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);
        const size_t previous_action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
        const size_t reserved = navigation_rows + previous_action_rows;
        const size_t content_rows = rows > reserved ? rows - reserved : 1;
        displayed = active_view(content_rows, columns);
        action_bar.set(displayed.actions, displayed.action_toolbar);
        section_bar.set(displayed.sections);
        const size_t current_action_rows = action_bar.rows(render_columns) + 1 + (displayed.action_toolbar ? displayed.shortcuts.size() : 0);
        const size_t current_navigation_rows = tui_button_row_count(navigation_labels, render_columns) + 1 + section_bar.rows(render_columns);

        if (current_action_rows != previous_action_rows || current_navigation_rows != navigation_rows) {
            const size_t current_reserved = current_navigation_rows + current_action_rows;
            displayed = active_view(rows > current_reserved ? rows - current_reserved : 1, columns);
            action_bar.set(displayed.actions, displayed.action_toolbar);
            section_bar.set(displayed.sections);
        }

        list_viewports.apply(displayed.primary, list_context());
        list_viewports.apply(displayed.secondary, list_context(true));
        view_dirty = false;
    }

    if (context_menu.visible() && !context_matches(displayed)) {
        context_menu.close();
        menu_binding.reset();
    }

    const auto width = static_cast<int>(columns);
    const auto height = static_cast<int>(rows);

    if (screen && screen->dimx() == width && screen->dimy() == height) {
        screen->Clear();
    } else {
        screen.emplace(width, height);
    }

    Render(*screen, root->Render());
    list_viewports.remember(displayed.primary, areas.primary, list_context());
    list_viewports.remember(displayed.secondary, areas.secondary, list_context(true));

    if (tui_selectable_list(displayed.primary)) {
        displayed.primary.offset = areas.primary.first_row;
    }

    if (
        file_click &&
        (!displayed.primary.double_click_opens ||
            file_click->row >= displayed.primary.lines.size() ||
            displayed.primary.lines[file_click->row] != file_click->filename)
    ) {
        file_click.reset();
    }

    if (!displayed.secondary.title.empty()) {
        scroll_details_to(areas.secondary.first_row);
        displayed.secondary.offset = areas.secondary.first_row;
    } else if (help || page == Page::Status) {
        info_offset = areas.primary.first_row;
        displayed.primary.offset = info_offset;
    } else if (displayed.primary.wrap && !displayed.primary.selectable) {
        scroll_details_to(areas.primary.first_row);
        displayed.primary.offset = areas.primary.first_row;
    }

    drawable = true;
    rendered_frame = screen->ToString();

    if (!clipboard_request.empty()) {
        return std::exchange(clipboard_request, {}) + rendered_frame;
    }

    return rendered_frame;
}

std::optional<TuiTextCursor> TuiWorkspace::caret() const {
    if (
        context_menu.visible() ||
        !drawable ||
        view_dirty ||
        !displayed.primary.caret ||
        areas.primary.visible_rows == 0
    ) {
        return {};
    }

    const auto& position = *displayed.primary.caret;

    if (position.row < areas.primary.first_row || position.row - areas.primary.first_row >= areas.primary.visible_rows) {
        return {};
    }

    const auto row = static_cast<size_t>(areas.primary.box.y_min) + position.row - areas.primary.first_row;
    const auto column = static_cast<size_t>(areas.primary.box.x_min) + position.column;

    if (row >= render_rows || column >= render_columns) {
        return {};
    }

    return TuiTextCursor{row, column};
}

}
