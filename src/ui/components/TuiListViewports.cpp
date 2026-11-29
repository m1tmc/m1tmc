// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include <algorithm>

namespace m1tmc {

using std::min;
using std::optional;
using std::size_t;
using std::string;

namespace {

string list_row_identity(const TuiPanel& panel, size_t index) {
    if (index < panel.row_keys.size()) {
        return panel.row_keys[index];
    }

    const auto& row = panel.lines[index];

    return row.starts_with("> ") || row.starts_with("  ") ? row.substr(2) : row;
}

}

bool tui_selectable_list(const TuiPanel& panel) {
    return panel.selectable && !panel.wrap && !panel.text_area && !panel.caret;
}

size_t tui_list_first_row(const TuiPanel& panel, size_t visible, size_t count) {
    size_t first = min(panel.offset, count > visible ? count - visible : 0);

    if (panel.selected && ((!tui_selectable_list(panel) && !panel.viewport_owned) || panel.reveal_selection)) {
        if (tui_selectable_list(panel)) {
            const auto selected = min(*panel.selected, count ? count - 1 : 0);

            if (selected < first) {
                first = selected;
            } else if (selected - first >= visible) {
                first = selected - visible + 1;
            }
        } else if (*panel.selected >= visible) {
            first = *panel.selected - visible + 1;
        }
    }

    return min(first, count > visible ? count - visible : 0);
}

optional<size_t> TuiPanelArea::row_at(int x, int y) const {
    if (!box.Contain(x, y) || visible_rows == 0) {
        return {};
    }

    const auto row = static_cast<size_t>(y - box.y_min);

    if (row >= visible_rows) {
        return {};
    }

    return first_row + row;
}

size_t TuiPanelArea::scrollbar_offset(int y, int grab) const {
    const auto travel = track_rows > thumb_rows ? track_rows - thumb_rows : 0;

    if (!travel) {
        return 0;
    }

    const auto position = std::clamp(y - scrollbar.y_min - grab, 0, static_cast<int>(travel));

    return static_cast<size_t>(position) * maximum_offset / travel;
}

size_t TuiPanelArea::scroll_offset(int amount) const {
    return static_cast<size_t>(std::clamp(static_cast<long long>(first_row) + amount, 0LL, static_cast<long long>(maximum_offset)));
}

bool TuiScrollbarDrag::mouse(const TuiPanelArea& area, const ftxui::Mouse& mouse, size_t& offset) {
    if (mouse.shift || mouse.meta || mouse.control) {
        cancel();
        return false;
    }

    if (dragging) {
        if (mouse.motion == ftxui::Mouse::Released) {
            cancel();
        } else if (mouse.button == ftxui::Mouse::Left) {
            const auto travel = area.track_rows > area.thumb_rows ? area.track_rows - area.thumb_rows : 1;
            const auto position = static_cast<long long>(start_offset) + static_cast<long long>(mouse.y - start_y) * static_cast<long long>(area.maximum_offset) / static_cast<long long>(travel);
            offset = static_cast<size_t>(std::clamp(position, 0LL, static_cast<long long>(area.maximum_offset)));
        }

        return true;
    }

    if (
        area.track_rows &&
        area.scrollbar.Contain(mouse.x, mouse.y) &&
        mouse.button == ftxui::Mouse::Left &&
        mouse.motion == ftxui::Mouse::Pressed
    ) {
        const auto row = static_cast<size_t>(mouse.y - area.scrollbar.y_min);
        dragging = row >= area.thumb_start && row - area.thumb_start < area.thumb_rows;
        start_y = mouse.y;
        start_offset = area.first_row;

        if (!dragging) {
            offset = area.scrollbar_offset(mouse.y, static_cast<int>(area.thumb_rows / 2));
        }

        return true;
    }

    return false;
}

void TuiScrollbarDrag::cancel() {
    dragging = false;
}

string TuiListViewports::key(const TuiPanel& panel, const string& context) const {
    return context + '/' + (panel.list_key.empty() ? panel.title.substr(0, panel.title.find(" |")) : panel.list_key);
}

void TuiListViewports::apply(TuiPanel& panel, const string& context) {
    if (!tui_selectable_list(panel) || panel.viewport_owned) {
        return;
    }

    auto& state = lists[key(panel, context)];

    if (state.generation != panel.list_generation) {
        state = {};
        state.generation = panel.list_generation;
    }

    if (!state.reveal && !state.anchor.empty() && !panel.total_rows) {
        for (size_t row = 0; row < panel.lines.size(); ++row) {
            if (list_row_identity(panel, row) == state.anchor) {
                state.offset = row;
                break;
            }
        }
    }

    if (
        panel.selected &&
        state.selected != panel.selected &&
        (panel.total_rows ||
            (*panel.selected >= panel.line_offset &&
                *panel.selected - panel.line_offset < panel.lines.size() &&
                list_row_identity(panel, *panel.selected - panel.line_offset) != state.selected_row))
    ) {
        state.reveal = true;
    }

    panel.offset = panel.follow_selection ? 0 : state.offset;
    panel.reveal_selection = panel.follow_selection || state.reveal;
}

void TuiListViewports::remember(const TuiPanel& panel, const TuiPanelArea& area, const string& context) {
    if (!tui_selectable_list(panel) || panel.viewport_owned) {
        return;
    }

    auto& state = lists[key(panel, context)];
    state.offset = area.first_row;
    state.selected = panel.selected;
    state.selected_row = panel.selected && *panel.selected >= panel.line_offset && *panel.selected - panel.line_offset < panel.lines.size()
                             ? list_row_identity(panel, *panel.selected - panel.line_offset)
                             : string{};
    state.reveal = false;
    state.anchor.clear();

    if (area.first_row >= panel.line_offset && area.first_row - panel.line_offset < panel.lines.size()) {
        state.anchor = list_row_identity(panel, area.first_row - panel.line_offset);
    }
}

void TuiListViewports::reveal(const TuiPanel& panel, const string& context) {
    if (tui_selectable_list(panel) && !panel.viewport_owned) {
        auto& state = lists[key(panel, context)];
        state.reveal = true;
        state.anchor.clear();
    }
}

void TuiListViewports::scroll_to(const TuiPanel& panel, size_t offset, const string& context) {
    auto& state = lists[key(panel, context)];
    state.offset = offset;
    state.reveal = false;
    state.anchor.clear();
}

bool TuiListViewports::mouse(const TuiPanel& panel, const TuiPanelArea& area, const ftxui::Mouse& mouse, const string& context) {
    if (!tui_selectable_list(panel)) {
        return false;
    }

    if (panel.viewport_owned) {
        return false;
    }

    auto& state = lists[key(panel, context)];
    auto offset = state.offset;

    if (!state.drag.mouse(area, mouse, offset)) {
        return false;
    }

    scroll_to(panel, offset, context);

    return true;
}

void TuiListViewports::cancel_drag() {
    for (auto& [key, state] : lists) {
        state.drag.cancel();
    }
}

void TuiListViewports::clear() {
    lists.clear();
}

}
