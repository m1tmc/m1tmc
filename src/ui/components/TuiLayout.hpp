// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <ftxui/component/component_base.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr unsigned char TERMINAL_KEY_ACTIONS = 129;
inline constexpr unsigned char TERMINAL_KEY_ESCAPE = 27;
inline constexpr unsigned char TERMINAL_KEY_INTERRUPT = 3;
inline constexpr unsigned char TERMINAL_KEY_QUIT = 4;
inline constexpr unsigned char TERMINAL_KEY_FINISH = 5;
inline constexpr unsigned char TERMINAL_KEY_FILTERS = 6;
inline constexpr unsigned char TERMINAL_KEY_LAYOUT = 12;
inline constexpr unsigned char TERMINAL_KEY_BACKSPACE = 8;
inline constexpr unsigned char TERMINAL_KEY_DELETE = 127;
inline constexpr unsigned char TERMINAL_KEY_SAVE = 19;
inline constexpr unsigned char TERMINAL_KEY_CLEAR = 21;
inline constexpr unsigned char TERMINAL_KEY_RELOAD = 18;
inline constexpr std::size_t MINIMUM_TERMINAL_COLUMNS = 80;
inline constexpr std::size_t MINIMUM_TERMINAL_ROWS = 24;
inline constexpr std::size_t MINIMUM_WORKSPACE_ROWS = MINIMUM_TERMINAL_ROWS;
inline constexpr std::size_t MAXIMUM_TERMINAL_COLUMNS = 200;
inline constexpr std::size_t MAXIMUM_TERMINAL_ROWS = 70;
inline constexpr std::size_t PANEL_BORDER_COLUMNS = 2;
inline constexpr std::size_t MAXIMUM_PANEL_LINE_CHARACTERS = 4096;
inline constexpr int TERMINAL_PAGE_STEP = 10;
inline constexpr int TERMINAL_LIST_BOUNDARY_STEP = 10000;

struct TuiAction {
    std::string label;
    unsigned char key = 0;
    bool enabled = true;
    bool active = false;
    bool dangerous = false;
    bool primary = false;
    bool operator==(const TuiAction&) const = default;
};

struct TuiTextCursor {
    std::size_t row = 0;
    std::size_t column = 0;
    bool operator==(const TuiTextCursor&) const = default;
};

enum class TuiPacketFamily { Other, Movement, Entity, Inventory, Chat, World, Connection };

struct TuiPacketLabel {
    std::size_t offset;
    std::size_t length;
    TuiPacketFamily family;
};

struct TuiTextRange {
    std::size_t offset;
    std::size_t length;
    bool operator==(const TuiTextRange&) const = default;
};

enum class TuiTone { Data, Muted, Accent, Field, Type, Value, Modified, Error, Overlap };

ftxui::Color tui_tone_color(TuiTone tone);
std::string tui_timestamp(std::int64_t unix_us, bool include_date = true);

struct TuiStyledRange {
    std::size_t offset;
    std::size_t length;
    TuiTone tone;
};

TuiPacketFamily tui_packet_family(std::string_view name);

struct TuiPanel {
    std::string title;
    std::string heading;
    std::vector<std::string> lines;
    std::optional<std::size_t> selected;
    std::size_t offset = 0;
    bool wrap = true;
    bool selectable = false;
    std::optional<TuiTextCursor> caret;
    std::size_t first_column = 0;
    bool double_click_opens = false;
    std::string list_key;
    std::vector<std::string> row_keys;
    std::uint64_t list_generation = 0;
    bool follow_selection = false;
    std::optional<std::size_t> total_rows;
    std::size_t line_offset = 0;
    bool reveal_selection = true;
    bool text_area = false;
    bool packet_colors = false;
    std::vector<std::optional<TuiPacketLabel>> packet_labels;
    std::vector<std::vector<TuiTextRange>> highlights;
    std::vector<std::vector<TuiStyledRange>> styles;
    std::vector<std::string> field_paths;
    bool highlight_selected_row = true;
    bool focused = false;
    bool paused = false;
    bool viewport_owned = false;
    bool compact = false;
    std::optional<std::size_t> divider_row;
};

struct TuiPanelArea {
    ftxui::Box box;
    std::size_t first_row = 0;
    std::size_t visible_rows = 0;
    std::size_t maximum_offset = 0;
    std::vector<std::size_t> source_rows;
    ftxui::Box scrollbar;
    std::size_t thumb_start = 0;
    std::size_t thumb_rows = 0;
    std::size_t track_rows = 0;
    std::size_t scrollbar_offset(int y, int grab = 0) const;
    std::optional<std::size_t> row_at(int x, int y) const;
    std::size_t scroll_offset(int amount) const;
};

class TuiScrollbarDrag {
public:
    bool mouse(const TuiPanelArea& area, const ftxui::Mouse& mouse, std::size_t& offset);
    void cancel();

private:
    bool dragging = false;
    int start_y = 0;
    std::size_t start_offset = 0;
};

bool tui_selectable_list(const TuiPanel& panel);
std::size_t tui_list_first_row(const TuiPanel& panel, std::size_t visible, std::size_t count);

class TuiListViewports {
public:
    void apply(TuiPanel& panel, const std::string& context);
    void remember(const TuiPanel& panel, const TuiPanelArea& area, const std::string& context);
    void reveal(const TuiPanel& panel, const std::string& context);
    void scroll_to(const TuiPanel& panel, std::size_t offset, const std::string& context);
    bool mouse(const TuiPanel& panel, const TuiPanelArea& area, const ftxui::Mouse& mouse, const std::string& context);
    void cancel_drag();
    void clear();

private:
    struct Viewport {
        std::uint64_t generation = 0;
        std::size_t offset = 0;
        bool reveal = true;
        std::string anchor;
        std::optional<std::size_t> selected;
        std::string selected_row;
        TuiScrollbarDrag drag;
    };
    std::string key(const TuiPanel& panel, const std::string& context) const;
    std::map<std::string, Viewport> lists;
};

struct TuiPageAreas {
    TuiPanelArea primary;
    TuiPanelArea secondary;
    ftxui::Box primary_frame;
    ftxui::Box secondary_frame;
    bool resizable = false;
    bool stacked = false;
    bool divider_at(int x, int y) const;
};

struct TuiPage {
    bool investigation = false;
    bool byte_inspector = false;
    std::string title;
    std::vector<std::string> status;
    std::vector<TuiTone> status_tones;
    TuiPanel primary;
    TuiPanel secondary;
    std::size_t primary_columns = 0;
    bool stacked = false;
    bool resizable = false;
    std::size_t primary_rows = 0;
    std::string message;
    TuiTone message_tone = TuiTone::Modified;
    std::string prompt;
    std::vector<std::string> shortcuts;
    std::vector<TuiAction> actions;
    std::vector<TuiAction> sections;
    bool sections_after_status = false;
    bool action_toolbar = false;
    bool action_focus_hint = false;
};

class TuiActionBar {
public:
    explicit TuiActionBar(std::function<void(unsigned char)> activate);
    TuiActionBar(const TuiActionBar&) = delete;
    TuiActionBar& operator=(const TuiActionBar&) = delete;
    void set(const std::vector<TuiAction>& actions, bool toolbar = false);
    void focus_next(bool reverse = false, bool from_start = false);
    bool activate_focused();
    std::size_t rows(std::size_t columns) const;
    ftxui::Element render(std::size_t columns) const;
    ftxui::Element render_vertical() const;
    ftxui::Component component() const;

private:
    bool toolbar = false;
    bool focus_valid = false;
    std::function<void(unsigned char)> activate;
    std::vector<TuiAction> actions;
    std::vector<std::string> labels;
    std::vector<ftxui::Component> buttons;
    ftxui::Component controls;
};

class TuiContextMenu {
public:
    explicit TuiContextMenu(std::function<void(unsigned char)> activate);
    void open(const std::vector<TuiAction>& actions, int x, int y);
    void close();
    bool visible() const;
    void key(unsigned char value);
    void escape(std::string_view sequence);
    void mouse(const ftxui::Mouse& mouse, std::string_view sequence);
    ftxui::Element render(ftxui::Element background, std::size_t columns, std::size_t rows);

private:
    TuiActionBar actions;
    std::size_t count = 0;
    std::size_t width = 0;
    int x = 0;
    int y = 0;
    bool opened = false;
    ftxui::Box box;
};

void tui_highlight_packet(TuiPanel& panel, std::size_t row, std::string_view name);

struct MinecraftPacket;
struct PacketContext;
std::vector<TuiStyledRange> tui_packet_field_styles(std::string_view line);
TuiPanel tui_packet_details(const MinecraftPacket& packet, const PacketContext& context);
TuiPanel tui_packet_comparison(const MinecraftPacket& original, const MinecraftPacket& edited, const PacketContext& context);

enum class PacketTestRunCaseStatus;
std::string tui_test_run_case_label(PacketTestRunCaseStatus status);
TuiTone tui_test_run_case_tone(PacketTestRunCaseStatus status);
struct PacketTestRunSnapshot;
struct PacketTestRunCase;
struct PacketTestRunResponses;
std::vector<std::string> tui_test_run_summary(const PacketTestRunSnapshot& test_run);
std::string tui_observation_summary(const PacketTestRunResponses& observations);
std::string tui_test_run_case_summary(const PacketTestRunCase& item);

std::string terminal_text(std::string_view text, std::size_t maximum);
std::string tui_pad_columns(std::string_view text, std::size_t columns);
std::vector<std::string> wrap_terminal_lines(std::string_view text, std::size_t width);
TuiTextCursor tui_editor_panel(TuiPanel& panel, std::string_view text, std::size_t cursor, std::size_t columns, std::size_t& first_column, bool show_caret);

std::size_t tui_panel_rows(const TuiPage& page, std::size_t rows);
ftxui::Element tui_shell(ftxui::Element contents);
ftxui::Element tui_page_body(const TuiPage& page, std::size_t columns, std::size_t rows, TuiPageAreas* areas = nullptr, ftxui::Element context_actions = nullptr);
std::string render_tui_page(const TuiPage& page, std::size_t columns, std::size_t rows, TuiPageAreas* areas = nullptr);
std::size_t tui_button_row_count(const std::vector<std::string>& labels, std::size_t columns);
ftxui::Element tui_button_rows(const std::vector<ftxui::Component>& buttons, const std::vector<std::string>& labels, std::size_t columns);
ftxui::Element tui_button_label(const ftxui::EntryState& state, bool selected = false, bool dangerous = false);
ftxui::ButtonOption tui_button_style();
std::optional<int> terminal_vertical_step(std::string_view sequence);
std::optional<ftxui::Mouse> decode_terminal_mouse(std::string_view sequence, std::size_t columns, std::size_t rows, std::size_t top_rows = 0);

}
