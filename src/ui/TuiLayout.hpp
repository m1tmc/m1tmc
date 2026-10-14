#pragma once

#include <ftxui/component/component_options.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr unsigned char TERMINAL_KEY_ESCAPE = 27;
inline constexpr unsigned char TERMINAL_KEY_QUIT = 4;
inline constexpr unsigned char TERMINAL_KEY_FINISH = 5;
inline constexpr unsigned char TERMINAL_KEY_BACKSPACE = 8;
inline constexpr unsigned char TERMINAL_KEY_DELETE = 127;
inline constexpr unsigned char TERMINAL_KEY_SAVE = 19;
inline constexpr unsigned char TERMINAL_KEY_CLEAR = 21;
inline constexpr unsigned char TERMINAL_KEY_RELOAD = 18;
inline constexpr std::size_t MINIMUM_TERMINAL_COLUMNS = 80;
inline constexpr std::size_t MINIMUM_TERMINAL_ROWS = 20;
inline constexpr std::size_t MINIMUM_WORKSPACE_ROWS = 24;
inline constexpr std::size_t MAXIMUM_TERMINAL_COLUMNS = 200;
inline constexpr std::size_t MAXIMUM_TERMINAL_ROWS = 70;
inline constexpr int TERMINAL_PAGE_STEP = 10;
inline constexpr int TERMINAL_LIST_BOUNDARY_STEP = 10000;


struct TuiAction {
    std::string label;
    unsigned char key = 0;
    bool enabled = true;
    bool operator==(const TuiAction&) const = default;
};

struct TuiPanel {
    std::string title;
    std::vector<std::string> lines;
    std::optional<std::size_t> selected;
    std::size_t offset = 0;
    bool wrap = true;
};

struct TuiPage {
    std::string title;
    std::vector<std::string> status;
    TuiPanel primary;
    TuiPanel secondary;
    std::size_t primary_columns = 0;
    bool stacked = false;
    std::size_t primary_rows = 0;
    std::string message;
    std::string prompt;
    std::vector<std::string> shortcuts;
    std::vector<TuiAction> actions;
};

std::string terminal_text(std::string_view text, std::size_t maximum);
std::vector<std::string> wrap_terminal_lines(std::string_view text, std::size_t width);

std::size_t tui_panel_rows(const TuiPage& page, std::size_t rows);
ftxui::Element tui_page_body(const TuiPage& page, std::size_t columns, std::size_t rows);
std::string render_tui_page(const TuiPage& page, std::size_t columns, std::size_t rows);
ftxui::Element tui_button_label(const ftxui::EntryState& state, bool selected = false);
ftxui::ButtonOption tui_button_style();
std::optional<ftxui::Mouse> decode_terminal_mouse(std::string_view sequence);

}
