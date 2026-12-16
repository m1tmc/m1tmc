// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include <ftxui/component/event.hpp>

#include <algorithm>
#include <cstdlib>

namespace m1tmc {

using ftxui::Event;
using ftxui::Mouse;
using std::size_t;
using std::string_view;
using std::chrono::steady_clock;

namespace {

constexpr auto FILE_DOUBLE_CLICK_INTERVAL = std::chrono::milliseconds(500);

}

void TuiWorkspace::cancel_drag() {
    list_viewports.cancel_drag();
    inspector.cancel_drag();
    entities.cancel_byte_drag();
    fingerprint.cancel_byte_drag();
    packet_testing.cancel_byte_drag();
    test_results.cancel_byte_drag();

    if (!pane_drag) {
        return;
    }

    if (pane_drag->original) {
        preferences.panes[pane_drag->view] = *pane_drag->original;
    } else {
        preferences.panes.erase(pane_drag->view);
    }

    pane_drag.reset();
    view_dirty = true;
}

void TuiWorkspace::update_drag(const Mouse& mouse) {
    auto& drag = *pane_drag;
    const int coordinate = drag.stacked ? mouse.y : mouse.x;

    if (!drag.changed && coordinate == drag.start) {
        return;
    }

    const int total = drag.stacked ? drag.secondary.y_max - drag.primary.y_min + 1 - 4 : drag.secondary.x_max - drag.primary.x_min + 1;

    if (total < (drag.stacked ? 2 : 48)) {
        return;
    }

    const int first = drag.stacked ? coordinate - drag.grab_offset - drag.primary.y_min - 1 : coordinate - drag.grab_offset - drag.primary.x_min + 1;
    const int minimum = drag.stacked ? 1 : 24;
    const int clamped = std::clamp(first, minimum, total - minimum);
    const auto percent = static_cast<size_t>(std::clamp((clamped * 100 + total - 1) / total, static_cast<int>(MINIMUM_PANE_PERCENT), static_cast<int>(MAXIMUM_PANE_PERCENT)));
    auto& size = preferences.panes[drag.view];
    (drag.stacked ? size.height_percent : size.width_percent) = percent;
    drag.changed = true;
    view_dirty = true;
}

bool TuiWorkspace::drag_mouse(const Mouse& mouse) {
    const bool modified = mouse.shift || mouse.meta || mouse.control;

    if (pane_drag) {
        if (
            modified ||
            mouse.x < 0 ||
            mouse.y < 0 ||
            mouse.button != Mouse::Left ||
            (mouse.motion != Mouse::Moved && mouse.motion != Mouse::Released)
        ) {
            cancel_drag();
            return true;
        }

        update_drag(mouse);

        if (mouse.motion == Mouse::Released) {
            const bool changed = pane_drag->changed;
            pane_drag.reset();

            if (changed) {
                save_preferences();
            }
        }

        return true;
    }

    if (
        !modified &&
        mouse.button == Mouse::Left &&
        mouse.motion == Mouse::Pressed &&
        !view_dirty &&
        (!input_active() || displayed.byte_inspector) &&
        areas.divider_at(mouse.x, mouse.y)
    ) {
        const auto name = layout_key(displayed.byte_inspector);
        const auto found = preferences.panes.find(name);
        const auto original = found == preferences.panes.end() ? std::optional<TuiPaneSize>{} : std::optional<TuiPaneSize>{found->second};
        const int coordinate = areas.stacked ? mouse.y : mouse.x;
        const int edge = areas.stacked ? areas.primary_frame.y_max : areas.primary_frame.x_max;
        pane_drag = PaneDrag{name, original, areas.primary_frame, areas.secondary_frame, areas.stacked, coordinate, coordinate - edge};
        file_click.reset();
        return true;
    }

    return false;
}

void TuiWorkspace::click_row(const Mouse& mouse, size_t row) {
    const auto now = steady_clock::now();
    const bool file = displayed.primary.double_click_opens;
    const auto current_row = file_click ? file_click->row : *displayed.primary.selected;
    const bool open = file &&
        file_click &&
        file_click->released &&
        row == file_click->row &&
        displayed.primary.lines[row] == file_click->filename &&
        mouse.y == file_click->y &&
        std::abs(mouse.x - file_click->x) <= 1 &&
        now - file_click->time <= FILE_DOUBLE_CLICK_INTERVAL;

    if (open) {
        key('\r');
        return;
    }

    navigate(static_cast<int>(row) - static_cast<int>(current_row));

    if (file) {
        file_click = FileClick{now, displayed.primary.lines[row], row, mouse.x, mouse.y};
    }
}

void TuiWorkspace::mouse(string_view sequence, size_t top_rows) {
    if (!drawable) {
        return;
    }

    rendered_frame.clear();
    auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows, top_rows);

    if (!mouse) {
        cancel_drag();
        file_click.reset();
        return;
    }

    if (context_menu.visible()) {
        if (!context_matches(active_view(render_rows, render_columns))) {
            context_menu.close();
            menu_binding.reset();
        } else {
            context_menu.mouse(*mouse, sequence);

            if (!context_menu.visible()) {
                menu_binding.reset();
            }
        }

        view_dirty = true;
        return;
    }

    if (
        !view_dirty &&
        mouse->button == Mouse::Right &&
        mouse->motion == Mouse::Pressed &&
        !mouse->shift &&
        !mouse->meta &&
        !mouse->control &&
        !context_actions(displayed).empty()
    ) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);

        if (row) {
            const auto current = *displayed.primary.selected;

            if (page == Page::Repeater && repeater.select_field_row(*row)) {
                list_viewports.reveal(displayed.primary, list_context());
            } else {
                navigate(static_cast<int>(*row) - static_cast<int>(current));
            }

            open_context_menu(mouse->x, mouse->y);
            return;
        }
    }

    if (
        !help &&
        displayed.byte_inspector &&
        (inspector.mouse(areas, *mouse) ||
            (page == Page::Entities && entities.byte_mouse(areas, *mouse)) ||
            (page == Page::Server && fingerprint.byte_mouse(areas, *mouse)) ||
            (packet_testing.visible && packet_testing.byte_mouse(areas, *mouse)) ||
            (page == Page::TestResults && test_results.byte_mouse(areas, *mouse)))
    ) {
        file_click.reset();
        view_dirty = true;
        return;
    }

    if (
        !help &&
        (list_viewports.mouse(displayed.primary, areas.primary, *mouse, list_context()) ||
            list_viewports.mouse(displayed.secondary, areas.secondary, *mouse, list_context(true)))
    ) {
        file_click.reset();
        pause_following();
        view_dirty = true;
        return;
    }

    if (drag_mouse(*mouse)) {
        return;
    }

    const bool plain_click = mouse->button == Mouse::Left &&
        mouse->motion == Mouse::Pressed &&
        !mouse->shift &&
        !mouse->meta &&
        !mouse->control;

    if (file_click && mouse->motion == Mouse::Released) {
        if (
            mouse->button == Mouse::Left &&
            !mouse->shift &&
            !mouse->meta &&
            !mouse->control &&
            mouse->y == file_click->y &&
            std::abs(mouse->x - file_click->x) <= 1
        ) {
            file_click->released = true;
        } else {
            file_click.reset();
        }

        return;
    }

    if (mouse->motion == Mouse::Moved && mouse->button == Mouse::Left) {
        file_click.reset();
    }

    if (
        plain_click &&
        !view_dirty &&
        !inspector.visible &&
        displayed.primary.caret &&
        areas.primary.box.Contain(mouse->x, mouse->y)
    ) {
        const auto row = areas.primary.first_row + static_cast<size_t>(mouse->y - areas.primary.box.y_min);
        const auto column = displayed.primary.first_column + static_cast<size_t>(mouse->x - areas.primary.box.x_min);

        if (page == Page::Repeater) {
            view_dirty = repeater.place_document_cursor(row, column);
        } else if (page == Page::Scripts) {
            view_dirty = scripts.place_cursor(row, column);
        }

        return;
    }

    if (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown) {
        file_click.reset();

        if (mouse->motion != Mouse::Pressed || (input_active() && !tui_selectable_list(displayed.primary)) || view_dirty) {
            return;
        }

        const int amount = mouse->button == Mouse::WheelUp ? -1 : 1;

        if (
            tui_selectable_list(displayed.secondary) &&
            (areas.secondary.box.Contain(mouse->x, mouse->y) ||
                (areas.secondary.track_rows && areas.secondary.scrollbar.Contain(mouse->x, mouse->y)))
        ) {
            list_viewports.scroll_to(displayed.secondary, areas.secondary.scroll_offset(amount), list_context(true));
            view_dirty = true;
        } else if (areas.secondary.box.Contain(mouse->x, mouse->y) && areas.secondary.visible_rows > 0) {
            scroll_details(amount);
        } else if (
            (areas.primary.box.Contain(mouse->x, mouse->y) ||
                (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse->x, mouse->y))) &&
            areas.primary.visible_rows > 0
        ) {
            if (displayed.primary.wrap && !displayed.primary.selectable) {
                scroll_details(amount);
            } else if (tui_selectable_list(displayed.primary)) {
                list_viewports.scroll_to(displayed.primary, areas.primary.scroll_offset(amount), list_context());
                pause_following();
                view_dirty = true;
            } else {
                navigate(amount);
            }
        }

        return;
    }

    if (
        !help &&
        !view_dirty &&
        mouse->button == Mouse::Left &&
        mouse->motion == Mouse::Pressed &&
        !mouse->meta &&
        !mouse->control &&
        ((inspector.visible && inspector.select_at(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (packet_testing.visible && packet_testing.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::Entities && entities.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::Server && fingerprint.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)) ||
            (page == Page::TestResults && test_results.select_bytes(displayed, areas, mouse->x, mouse->y, mouse->shift)))
    ) {
        view_dirty = true;
        return;
    }

    if (
        plain_click &&
        !view_dirty &&
        !input_active() &&
        !help &&
        page == Page::Repeater &&
        !byte_inspector_visible()
    ) {
        const auto row = areas.secondary.row_at(mouse->x, mouse->y);
        const auto source = row && *row < areas.secondary.source_rows.size() ? areas.secondary.source_rows[*row] : row.value_or(0);

        if (row && source < displayed.secondary.field_paths.size() && !displayed.secondary.field_paths[source].empty()) {
            const auto path = displayed.secondary.field_paths[source];
            open_inspector();
            inspector.focus_field(path);
            view_dirty = true;
            return;
        }
    }

    if (
        plain_click &&
        !view_dirty &&
        !byte_inspector_visible() &&
        !help
    ) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);

        if (
            row &&
            ((packet_testing.visible && packet_testing.select_control_row(*row)) ||
                (!packet_testing.visible &&
                    ((page == Page::Repeater && repeater.select_field_row(*row)) ||
                        (page == Page::Intercept && intercept.select_rule_row(*row)))))
        ) {
            list_viewports.reveal(displayed.primary, list_context());
            view_dirty = true;
            return;
        }
    }

    const bool pending_file_selection = file_click && displayed.primary.double_click_opens;

    if (
        plain_click &&
        !input_active() &&
        (!view_dirty || pending_file_selection) &&
        displayed.primary.selectable &&
        displayed.primary.selected
    ) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);

        if (row) {
            click_row(*mouse, *row);
            return;
        }
    }

    if (mouse->motion == Mouse::Pressed) {
        file_click.reset();
    }

    if (!view_dirty) {
        root->OnEvent(Event::Mouse(sequence, *mouse));
    }
}

}
