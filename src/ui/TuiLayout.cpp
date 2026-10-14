#include "ui/TuiLayout.hpp"

#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <charconv>

namespace m1tmc {

using ftxui::ButtonOption;
using ftxui::Color;
using ftxui::Dimension::Fixed;
using ftxui::Element;
using ftxui::Elements;
using ftxui::EntryState;
using ftxui::Mouse;
using ftxui::Render;
using ftxui::Screen;
using ftxui::bold;
using ftxui::color;
using ftxui::dim;
using ftxui::flex;
using ftxui::filler;
using ftxui::hbox;
using ftxui::inverted;
using ftxui::size;
using ftxui::text;
using ftxui::vbox;
using ftxui::window;
using std::array;
using std::min;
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

Element panel_view(const TuiPanel& panel, size_t columns, size_t rows) {
    const size_t width = std::max(columns, PANEL_BORDER_COLUMNS + 1) - PANEL_BORDER_COLUMNS;
    vector<string> lines;
    for (const auto& line : panel.lines) {
        const auto safe = terminal_text(line, MAXIMUM_PANEL_LINE_CHARACTERS);
        if (!panel.wrap || safe.empty()) {
            lines.push_back(safe);
        } else {
            const auto wrapped = wrap_terminal_lines(safe, width);
            lines.insert(lines.end(), wrapped.begin(), wrapped.end());
        }
    }
    const size_t visible = std::max(size_t{1}, rows);
    size_t first = min(panel.offset, lines.size() > visible ? lines.size() - visible : 0);
    if (panel.selected && *panel.selected >= visible) {
        first = *panel.selected - visible + 1;
    }
    Elements content;
    for (size_t row = first; row < lines.size() && row - first < visible; ++row) {
        auto line = text(terminal_text(lines[row], width));
        if (panel.selected && row == *panel.selected) {
            line = line | bold | inverted;
        }
        content.push_back(line);
    }
    if (content.empty()) {
        content.push_back(text("No entries.") | dim);
    }
    content.push_back(filler());
    auto title = text(terminal_text(panel.title, width)) | bold | color(ACCENT);
    return window(title, vbox(content)) | size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(columns)) | flex;
}

}

string terminal_text(string_view text, size_t maximum) {
    string result;
    result.reserve(min(text.size(), maximum));
    for (const unsigned char character : text) {
        if (result.size() == maximum) {
            break;
        }
        result.push_back(character >= ' ' && character <= '~' ? static_cast<char>(character) : '?');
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
        const auto count = min(width, newline == string_view::npos ? text.size() : newline);
        lines.emplace_back(text.substr(0, count));
        text.remove_prefix(count);
        if (!text.empty() && text.front() == '\n') {
            text.remove_prefix(1);
        }
    }
    return lines;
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

Element tui_page_body(const TuiPage& page, size_t columns, size_t rows) {
    Elements content{text(terminal_text(page.title, columns)) | bold | color(ACCENT)};
    for (const auto& line : page.status) {
        content.push_back(text(terminal_text(line, columns)) | dim);
    }
    const size_t panel_rows = tui_panel_rows(page, rows);
    const bool split = !page.secondary.title.empty() || !page.secondary.lines.empty();
    if (split && page.stacked) {
        size_t primary_rows = page.primary_rows;
        if (primary_rows == 0) {
            primary_rows = panel_rows / 2;
        }
        primary_rows = std::clamp(primary_rows, size_t{1}, std::max(size_t{1}, panel_rows - 1));
        auto primary = panel_view(page.primary, columns, primary_rows) | size(ftxui::HEIGHT, ftxui::EQUAL, static_cast<int>(primary_rows + PANEL_BORDER_ROWS));
        content.push_back(vbox({primary, panel_view(page.secondary, columns, std::max(size_t{1}, panel_rows - primary_rows))}) | flex);
    } else if (split) {
        size_t primary_columns = page.primary_columns;
        if (primary_columns == 0) {
            primary_columns = columns / 2;
        }
        primary_columns = min(primary_columns, columns / 2 + columns / 4);
        content.push_back(hbox({panel_view(page.primary, primary_columns, panel_rows),
            panel_view(page.secondary, columns - primary_columns, panel_rows)}) | flex);
    } else {
        content.push_back(panel_view(page.primary, columns, panel_rows) | flex);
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

string render_tui_page(const TuiPage& page, size_t columns, size_t rows) {
    if (columns < MINIMUM_TERMINAL_COLUMNS - 1 || rows < MINIMUM_TERMINAL_ROWS) {
        return "Resize the terminal to at least 80 columns x 24 rows.";
    }
    columns = min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);
    if (columns == 0 || rows == 0) {
        return {};
    }
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, tui_page_body(page, columns, rows));
    return screen.ToString();
}

Element tui_button_label(const EntryState& state, bool selected) {
    auto label = text(" " + state.label + " ");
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

optional<Mouse> decode_terminal_mouse(string_view sequence) {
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
    mouse.y = values[2] - 1;
    return mouse;
}

}
