// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "ui/components/TuiTextInput.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <utility>

namespace m1tmc {

using ftxui::bold;
using ftxui::Button;
using ftxui::ButtonOption;
using ftxui::Color;
using ftxui::color;
using ftxui::Component;
using ftxui::dim;
using ftxui::Element;
using ftxui::Elements;
using ftxui::EntryState;
using ftxui::filler;
using ftxui::flex;
using ftxui::hbox;
using ftxui::inverted;
using ftxui::Mouse;
using ftxui::reflect;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::size;
using ftxui::string_width;
using ftxui::text;
using ftxui::vbox;
using ftxui::window;
using ftxui::Container::Horizontal;
using ftxui::Dimension::Fixed;
using std::array;
using std::min;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

constexpr size_t PANEL_BORDER_ROWS = 2;
constexpr size_t PANEL_BORDER_COLUMNS = 2;
constexpr size_t MAXIMUM_PANEL_LINE_CHARACTERS = 4096;
constexpr int MOUSE_BUTTON_MASK = 0x03;
constexpr int MOUSE_SHIFT_FLAG = 0x04;
constexpr int MOUSE_META_FLAG = 0x08;
constexpr int MOUSE_CONTROL_FLAG = 0x10;
constexpr int MOUSE_MOTION_FLAG = 0x20;
constexpr int MOUSE_WHEEL_FLAG = 0x40;
constexpr int MOUSE_WHEEL_DIRECTION_FLAG = 0x01;
const auto ACCENT = Color::CyanLight;

Color packet_color(TuiPacketFamily family) {
    switch (family) {
        case TuiPacketFamily::Movement:
            return Color::CyanLight;
        case TuiPacketFamily::Entity:
            return Color::MagentaLight;
        case TuiPacketFamily::Inventory:
            return Color::GreenLight;
        case TuiPacketFamily::Chat:
            return Color::YellowLight;
        case TuiPacketFamily::World:
            return Color::BlueLight;
        case TuiPacketFamily::Connection:
            return Color::GrayLight;
        default:
            return Color::Default;
    }
}

Element highlighted_line(const string& contents, vector<TuiTextRange> ranges) {
    std::ranges::sort(ranges, {}, &TuiTextRange::offset);
    Elements fragments;
    size_t position = 0;
    for (const auto& range : ranges) {
        const size_t start = min(range.offset, contents.size());
        const size_t end = start + min(range.length, contents.size() - start);
        if (end <= position) {
            continue;
        }
        if (start > position) {
            fragments.push_back(text(contents.substr(position, start - position)));
        }
        const size_t selected = std::max(start, position);
        fragments.push_back(text(contents.substr(selected, end - selected)) | bold | inverted);
        position = end;
    }
    fragments.push_back(text(contents.substr(position)));
    return hbox(fragments);
}

Element panel_view(const TuiPanel& panel, size_t columns, size_t rows, TuiPanelArea* area) {
    const bool text_area = panel.text_area || panel.caret.has_value();
    const size_t width = text_area ? columns : std::max(columns, PANEL_BORDER_COLUMNS + 1) - PANEL_BORDER_COLUMNS;
    vector<string> wrapped;
    vector<vector<TuiTextRange>> wrapped_highlights;
    if (panel.wrap) {
        for (size_t row = 0; row < panel.lines.size(); ++row) {
            const auto& line = panel.lines[row];
            const auto safe = terminal_text(line, MAXIMUM_PANEL_LINE_CHARACTERS);
            if (safe.empty()) {
                wrapped.emplace_back();
                wrapped_highlights.emplace_back();
            } else {
                const auto parts = wrap_terminal_lines(safe, width);
                size_t first = 0;
                for (const auto& part : parts) {
                    wrapped.push_back(part);
                    auto& highlights = wrapped_highlights.emplace_back();
                    if (row < panel.highlights.size()) {
                        for (const auto& range : panel.highlights[row]) {
                            const size_t start = min(range.offset, safe.size());
                            const size_t end = start + min(range.length, safe.size() - start);
                            const size_t selected = std::max(start, first);
                            const size_t last = min(end, first + part.size());
                            if (selected < last) {
                                highlights.push_back({selected - first, last - selected});
                            }
                        }
                    }
                    first += part.size();
                }
            }
        }
    }
    const auto& lines = panel.wrap ? wrapped : panel.lines;
    const auto& highlights = panel.wrap ? wrapped_highlights : panel.highlights;
    const size_t visible = std::max(size_t{1}, rows);
    size_t first = min(panel.offset, lines.size() > visible ? lines.size() - visible : 0);
    if (panel.double_click_opens && panel.selected) {
        if (*panel.selected < first) {
            first = *panel.selected;
        } else if (*panel.selected - first >= visible) {
            first = *panel.selected - visible + 1;
        }
    } else if (panel.selected && *panel.selected >= visible) {
        first = *panel.selected - visible + 1;
    }
    Elements content;
    for (size_t row = first; row < lines.size() && row - first < visible; ++row) {
        const auto contents = terminal_text(lines[row], width);
        auto line = text(contents);
        if (panel.packet_colors && !panel.wrap && !text_area && (!panel.selected || row != *panel.selected) && row < panel.packet_labels.size() &&
            panel.packet_labels[row]) {
            const auto& label = *panel.packet_labels[row];
            if (label.family != TuiPacketFamily::Other && label.offset < contents.size()) {
                const size_t length = min(label.length, contents.size() - label.offset);
                line = hbox({text(contents.substr(0, label.offset)), text(contents.substr(label.offset, length)) | color(packet_color(label.family)),
                    text(contents.substr(label.offset + length))});
            }
        }
        if (row < highlights.size() && !highlights[row].empty()) {
            line = highlighted_line(contents, highlights[row]);
        }
        if (panel.highlight_selected_row && panel.selected && row == *panel.selected && !text_area) {
            line = line | bold | inverted;
        }
        content.push_back(line);
    }
    if (content.empty()) {
        content.push_back(text("No entries.") | dim);
    }
    content.push_back(filler());
    auto body = vbox(content);
    if (area) {
        area->first_row = first;
        area->visible_rows = min(visible, lines.size() > first ? lines.size() - first : 0);
        area->maximum_offset = lines.size() > visible ? lines.size() - visible : 0;
        body = body | reflect(area->box);
    }
    auto title = text(terminal_text(panel.title, width)) | bold | color(ACCENT);
    if (text_area) {
        return vbox({title, separator(), body | flex}) | size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(columns)) | flex;
    }
    return window(title, body) | size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(columns)) | flex;
}

}

bool TuiPageAreas::divider_at(int x, int y) const {
    if (!resizable) {
        return false;
    }
    if (stacked) {
        return x > primary_frame.x_min && x < primary_frame.x_max && y >= primary_frame.y_max && y <= secondary_frame.y_min;
    }
    return y > primary_frame.y_min && y < primary_frame.y_max && x >= primary_frame.x_max && x <= secondary_frame.x_min;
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

size_t TuiPanelArea::scroll_offset(int amount) const {
    return static_cast<size_t>(std::clamp(static_cast<long long>(first_row) + amount, 0LL, static_cast<long long>(maximum_offset)));
}

string terminal_text(string_view text, size_t maximum) {
    string result;
    result.reserve(min(text.size(), maximum));
    size_t columns = 0;
    for (size_t index = 0; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index]);
        const size_t next = lead < 0x80 ? index + 1 : tui_next_character(text, index);
        const auto character = text.substr(index, next - index);
        const bool control = lead < ' ' || lead == 0x7f || (lead == 0xc2 && character.size() == 2 && static_cast<unsigned char>(character[1]) < 0xa0);
        const auto safe = control || !valid_tui_utf8(character) ? string_view("?") : character;
        const size_t width = static_cast<size_t>(std::max(0, string_width(safe)));
        if (width > maximum - columns) {
            break;
        }
        result += safe;
        columns += width;
        index = next;
    }
    return result;
}

vector<string> wrap_terminal_lines(string_view text, size_t width) {
    vector<string> lines;
    if (width == 0) {
        return lines;
    }
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto line = text.substr(0, newline);
        auto count = tui_character_at_column(line, width);
        if (count > 0 && count < line.size()) {
            const auto space = line.rfind(' ', count - 1);
            if (space != string_view::npos && space > count / 2) {
                count = space + 1;
            }
        }
        if (count == 0 && !line.empty()) {
            count = tui_next_character(line, 0);
        }
        lines.emplace_back(text.substr(0, count));
        text.remove_prefix(count);
        if (!text.empty() && text.front() == '\n') {
            text.remove_prefix(1);
        }
    }
    return lines;
}

TuiTextCursor tui_editor_panel(TuiPanel& panel, string_view text, size_t cursor, size_t columns, size_t& first_column, bool show_caret) {
    cursor = min(cursor, text.size());
    const auto row = static_cast<size_t>(std::count(text.begin(), text.begin() + cursor, '\n'));
    const auto newline = cursor ? text.rfind('\n', cursor - 1) : string_view::npos;
    const auto begin = newline == string_view::npos ? 0 : newline + 1;
    const auto column = tui_character_column(text.substr(begin), cursor - begin);
    columns = std::max(size_t{1}, columns);
    if (column < first_column) {
        first_column = column;
    } else if (column - first_column >= columns) {
        first_column = column - columns + 1;
    }
    panel.lines.clear();
    size_t start = 0;
    while (true) {
        const auto end = text.find('\n', start);
        const auto value = text.substr(start, end == string_view::npos ? text.size() - start : end - start);
        const auto line = tui_editor_line(value);
        auto first = tui_character_at_column(line, first_column);
        auto skipped = tui_character_column(line, first);
        if (skipped < first_column && first < line.size()) {
            first = tui_next_character(line, first);
            skipped = tui_character_column(line, first);
        }
        const size_t padding = skipped > first_column ? skipped - first_column : 0;
        panel.lines.push_back(string(padding, ' ') + line.substr(first));
        if (end == string_view::npos) {
            break;
        }
        start = end + 1;
    }
    panel.wrap = false;
    panel.text_area = true;
    panel.selected = row;
    panel.first_column = first_column;
    panel.caret.reset();
    if (show_caret) {
        panel.caret = TuiTextCursor{row, column - first_column};
    }
    return {row, column};
}

size_t tui_panel_rows(const TuiPage& page, size_t rows) {
    size_t reserved = 1 + page.status.size() + PANEL_BORDER_ROWS + page.shortcuts.size();
    if (page.stacked) {
        reserved += PANEL_BORDER_ROWS;
    }
    if (!page.message.empty()) {
        ++reserved;
    }
    if (!page.prompt.empty()) {
        ++reserved;
    }
    if (rows <= reserved) {
        return 1;
    }
    return rows - reserved;
}

Element tui_page_body(const TuiPage& page, size_t columns, size_t rows, TuiPageAreas* areas) {
    TuiPanelArea* primary_area = nullptr;
    TuiPanelArea* secondary_area = nullptr;
    if (areas) {
        *areas = {};
        primary_area = &areas->primary;
        secondary_area = &areas->secondary;
    }
    Elements content{text(terminal_text(page.title, columns)) | bold | color(ACCENT)};
    for (const auto& line : page.status) {
        content.push_back(text(terminal_text(line, columns)) | dim);
    }
    const size_t panel_rows = tui_panel_rows(page, rows);
    const bool split = !page.secondary.title.empty() || !page.secondary.lines.empty();
    if (areas) {
        areas->resizable = split && page.resizable;
        areas->stacked = page.stacked;
    }
    if (split && page.stacked) {
        size_t primary_rows = page.primary_rows;
        if (primary_rows == 0) {
            primary_rows = panel_rows / 2;
        }
        primary_rows = std::clamp(primary_rows, size_t{1}, std::max(size_t{1}, panel_rows - 1));
        auto primary = panel_view(page.primary, columns, primary_rows, primary_area) |
            size(ftxui::HEIGHT, ftxui::EQUAL, static_cast<int>(primary_rows + PANEL_BORDER_ROWS));
        auto secondary = panel_view(page.secondary, columns, std::max(size_t{1}, panel_rows - primary_rows), secondary_area);
        if (areas) {
            primary = primary | reflect(areas->primary_frame);
            secondary = secondary | reflect(areas->secondary_frame);
        }
        content.push_back(vbox({primary, secondary}) | flex);
    } else if (split) {
        size_t primary_columns = page.primary_columns;
        if (primary_columns == 0) {
            primary_columns = columns / 2;
        }
        const size_t minimum_columns = min(size_t{24}, columns / 2);
        primary_columns = std::clamp(primary_columns, minimum_columns, columns - minimum_columns);
        auto primary = panel_view(page.primary, primary_columns, panel_rows, primary_area);
        auto secondary = panel_view(page.secondary, columns - primary_columns, panel_rows, secondary_area);
        if (areas) {
            primary = primary | reflect(areas->primary_frame);
            secondary = secondary | reflect(areas->secondary_frame);
        }
        content.push_back(hbox({primary, secondary}) | flex);
    } else {
        content.push_back(panel_view(page.primary, columns, panel_rows, primary_area) | flex);
    }
    if (!page.message.empty()) {
        content.push_back(text(terminal_text(page.message, columns)) | color(Color::YellowLight));
    }
    if (!page.prompt.empty()) {
        content.push_back(text(terminal_text(page.prompt, columns)) | bold | inverted);
    }
    for (const auto& line : page.shortcuts) {
        content.push_back(text(terminal_text(line, columns)) | dim);
    }
    return vbox(content);
}

string render_tui_page(const TuiPage& page, size_t columns, size_t rows, TuiPageAreas* areas) {
    if (areas) {
        *areas = {};
    }
    if (columns < MINIMUM_TERMINAL_COLUMNS - 1 || rows < MINIMUM_TERMINAL_ROWS) {
        return "Resize the terminal to at least 80 columns x 24 rows.";
    }
    columns = min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);
    if (columns == 0 || rows == 0) {
        return {};
    }
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, tui_page_body(page, columns, rows, areas));
    return screen.ToString();
}

Element tui_button_label(const EntryState& state, bool selected) {
    string contents = " " + state.label + " ";
    if (selected) {
        contents = '[' + state.label + ']';
    }
    auto label = text(contents);
    if (state.focused) {
        return label | bold | inverted;
    }
    if (selected) {
        return label | bold | color(ACCENT);
    }
    return label;
}

ButtonOption tui_button_style() {
    ButtonOption style;
    style.transform = [](const EntryState& state) {
        return tui_button_label(state);
    };
    return style;
}

size_t tui_button_row_count(const vector<string>& labels, size_t columns) {
    if (labels.empty()) {
        return 0;
    }
    size_t count = 1;
    size_t width = 0;
    for (const auto& label : labels) {
        const size_t button_width = label.size() + 2;
        if (width && width + button_width > columns) {
            ++count;
            width = 0;
        }
        width += button_width;
    }
    return count;
}

Element tui_button_rows(const vector<Component>& buttons, const vector<string>& labels, size_t columns) {
    Elements rows;
    Elements current;
    size_t width = 0;
    for (size_t index = 0; index < buttons.size(); ++index) {
        const size_t button_width = labels[index].size() + 2;
        if (width && width + button_width > columns) {
            rows.push_back(hbox(current));
            current.clear();
            width = 0;
        }
        current.push_back(buttons[index]->Render());
        width += button_width;
    }
    if (!current.empty()) {
        rows.push_back(hbox(current));
    }
    return vbox(rows);
}

TuiActionBar::TuiActionBar(std::function<void(unsigned char)> activate) : activate(move(activate)), controls(Horizontal({})) {
}

void TuiActionBar::set(const vector<TuiAction>& next) {
    if (actions == next) {
        return;
    }
    actions = next;
    buttons.clear();
    labels.clear();
    controls->DetachAllChildren();
    for (const auto& action : actions) {
        Component button;
        if (action.enabled) {
            auto style = tui_button_style();
            style.transform = [active = action.active](const EntryState& state) {
                return tui_button_label(state, active);
            };
            button = Button(action.label, [this, value = action.key] { activate(value); }, style);
        } else {
            button = Renderer([label = action.label] { return text(' ' + label + ' ') | dim; });
        }
        buttons.push_back(button);
        labels.push_back(action.label);
        controls->Add(button);
    }
}

size_t TuiActionBar::rows(size_t columns) const {
    return tui_button_row_count(labels, columns);
}

Element TuiActionBar::render(size_t columns) const {
    return tui_button_rows(buttons, labels, columns);
}

Component TuiActionBar::component() const {
    return controls;
}

optional<int> terminal_vertical_step(string_view sequence) {
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        return -1;
    }
    if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        return 1;
    }
    if (sequence == "\x1b[5~") {
        return -TERMINAL_PAGE_STEP;
    }
    if (sequence == "\x1b[6~") {
        return TERMINAL_PAGE_STEP;
    }
    return std::nullopt;
}

optional<Mouse> decode_terminal_mouse(string_view sequence, size_t columns, size_t rows, size_t top_rows) {
    if (columns == 0 || rows == 0) {
        return {};
    }
    if (!sequence.starts_with("\x1b[<") || (!sequence.ends_with('M') && !sequence.ends_with('m'))) {
        return {};
    }
    array<int, 3> values{};
    auto remaining = sequence.substr(3, sequence.size() - 4);
    for (size_t index = 0; index < values.size(); ++index) {
        const auto separator = remaining.find(';');
        const bool more_values_expected = index + 1 < values.size();
        if (more_values_expected && separator == string_view::npos) {
            return {};
        }
        if (!more_values_expected && separator != string_view::npos) {
            return {};
        }
        const auto token = remaining.substr(0, separator);
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), values[index]);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size()) {
            return {};
        }
        if (more_values_expected) {
            remaining.remove_prefix(separator + 1);
        }
    }
    const int flags = values[0];
    if (flags < 0 || values[1] <= 0 || values[2] <= 0) {
        return {};
    }
    Mouse mouse;
    mouse.button = static_cast<Mouse::Button>(flags & MOUSE_BUTTON_MASK);
    if (flags & MOUSE_WHEEL_FLAG) {
        mouse.button = Mouse::WheelUp;
        if (flags & MOUSE_WHEEL_DIRECTION_FLAG) {
            mouse.button = Mouse::WheelDown;
        }
    }
    mouse.motion = Mouse::Pressed;
    if (flags & MOUSE_MOTION_FLAG) {
        mouse.motion = Mouse::Moved;
    } else if (sequence.ends_with('m')) {
        mouse.motion = Mouse::Released;
    }
    mouse.shift = flags & MOUSE_SHIFT_FLAG;
    mouse.meta = flags & MOUSE_META_FLAG;
    mouse.control = flags & MOUSE_CONTROL_FLAG;
    mouse.x = values[1] - 1;
    mouse.y = values[2] - 1 - static_cast<int>(top_rows);
    if (mouse.x >= static_cast<int>(columns) || mouse.y < 0 || mouse.y >= static_cast<int>(rows)) {
        if (mouse.motion != Mouse::Moved) {
            return {};
        }
        mouse.x = -1;
        mouse.y = -1;
    }
    return mouse;
}

}
