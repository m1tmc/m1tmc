// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "ui/components/TuiTextInput.hpp"
#include "control/PacketCampaign.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <utility>

#ifdef RGB
#undef RGB
#endif

namespace m1tmc {

using ftxui::bold;
using ftxui::bgcolor;
using ftxui::underlined;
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
using std::to_string;
using std::vector;

string_view tui_campaign_case_label(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Pending:
            return "Not attempted";
        case PacketCampaignCaseStatus::Queued:
            return "Queued";
        case PacketCampaignCaseStatus::Written:
            return "Socket written";
        case PacketCampaignCaseStatus::Skipped:
            return "Skipped";
        case PacketCampaignCaseStatus::Failed:
            return "Failed";
        case PacketCampaignCaseStatus::Cancelled:
            return "Cancelled";
        case PacketCampaignCaseStatus::Unconfirmed:
            return "Write unconfirmed";
    }
    return "Unavailable";
}

TuiTone tui_campaign_case_tone(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Failed:
            return TuiTone::Error;
        case PacketCampaignCaseStatus::Queued:
        case PacketCampaignCaseStatus::Unconfirmed:
            return TuiTone::Modified;
        case PacketCampaignCaseStatus::Written:
            return TuiTone::Field;
        default:
            return TuiTone::Muted;
    }
}

vector<string> tui_experiment_summary(const PacketCampaignSnapshot& experiment) {
    size_t pending = 0;
    size_t queued = 0;
    size_t written = 0;
    size_t skipped = 0;
    size_t failed = 0;
    size_t cancelled = 0;
    size_t unconfirmed = 0;
    for (const auto& item : experiment.cases) {
        switch (item.status) {
            case PacketCampaignCaseStatus::Pending:
                ++pending;
                break;
            case PacketCampaignCaseStatus::Queued:
                ++queued;
                break;
            case PacketCampaignCaseStatus::Written:
                ++written;
                break;
            case PacketCampaignCaseStatus::Skipped:
                ++skipped;
                break;
            case PacketCampaignCaseStatus::Failed:
                ++failed;
                break;
            case PacketCampaignCaseStatus::Cancelled:
                ++cancelled;
                break;
            case PacketCampaignCaseStatus::Unconfirmed:
                ++unconfirmed;
                break;
        }
    }
    return {"Selected: " + to_string(experiment.cases.size()) + " | not attempted: " + to_string(pending) +
            " | skipped: " + to_string(skipped) + " | cancelled: " + to_string(cancelled),
        "Socket writes: " + to_string(written) + " | queued: " + to_string(queued) + " | unconfirmed: " + to_string(unconfirmed) +
            " | failed: " + to_string(failed)};
}

string tui_observation_summary(const PacketCampaignResponses& observations) {
    if (observations.status == PacketCampaignWindowStatus::NotStarted) {
        return "Observation: not started.";
    }
    if (observations.status == PacketCampaignWindowStatus::Disabled) {
        return "Observation: off.";
    }
    string result = "Observation window: " + string(packet_campaign_window_name(observations.status)) + "\n";
    if (!observations.observed_packets) {
        result += "No subsequent packets observed.\n";
    } else {
        result += "Subsequent packets: " + to_string(observations.observed_packets) + " | retained: " + to_string(observations.packets.size()) + "\n";
        if (observations.player_corrections) {
            result += "Player corrections: " + to_string(observations.player_corrections) + "\n";
        }
        if (observations.inventory_updates) {
            result += "Inventory updates: " + to_string(observations.inventory_updates) + "\n";
        }
        if (observations.disconnect_packets) {
            result += "Disconnect packets: " + to_string(observations.disconnect_packets) + "\n";
        }
        const auto classified = observations.player_corrections + observations.inventory_updates + observations.disconnect_packets;
        if (observations.observed_packets > classified) {
            result += "Other traffic: " + to_string(observations.observed_packets - classified) + "\n";
        }
    }
    if (observations.session_closed) {
        result += "Connection closed during observation.\n";
    }
    result += "Observed traffic does not establish causation or Minecraft acceptance.";
    return result;
}

string tui_experiment_case_summary(const PacketCampaignCase& item) {
    string result = "Case " + to_string(item.index) + " | " + string(tui_campaign_case_label(item.status)) + "\n";
    if (!item.error.empty()) {
        result += item.error + "\n";
    }
    if (item.status == PacketCampaignCaseStatus::Written) {
        result += "Minecraft acceptance: unverified.\n";
    }
    return result + tui_observation_summary(item.responses);
}

std::string tui_timestamp(std::int64_t unix_us, bool include_date) {
    const auto seconds = static_cast<std::time_t>(unix_us / 1000000);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &seconds) != 0) {
#else
    if (!gmtime_r(&seconds, &utc)) {
#endif
        return "time unavailable";
    }
    std::ostringstream output;
    output << std::put_time(&utc, include_date ? "%Y-%m-%d %H:%M:%S" : "%H:%M:%S") << '.' << std::setfill('0') << std::setw(3) << (unix_us / 1000) % 1000;
    if (include_date) {
        output << " UTC";
    }
    return output.str();
}

namespace {

constexpr size_t PANEL_BORDER_ROWS = 2;
constexpr size_t PANEL_BORDER_COLUMNS = 2;
constexpr int MOUSE_BUTTON_MASK = 0x03;
constexpr int MOUSE_SHIFT_FLAG = 0x04;
constexpr int MOUSE_META_FLAG = 0x08;
constexpr int MOUSE_CONTROL_FLAG = 0x10;
constexpr int MOUSE_MOTION_FLAG = 0x20;
constexpr int MOUSE_WHEEL_FLAG = 0x40;
constexpr int MOUSE_WHEEL_DIRECTION_FLAG = 0x01;
struct TuiColors {
    ftxui::Terminal::Color support;
    Color background;
    Color surface;
    Color foreground;
    Color selection;
    Color muted;
    Color accent;
    Color field;
    Color type;
    Color value;
    Color error;
    Color secondary;
};

const TuiColors& tui_colors() {
    static optional<TuiColors> colors;
    const auto support = ftxui::Terminal::ColorSupport();
    if (!colors || colors->support != support) {
        colors = TuiColors{support, Color::RGB(23, 20, 17), Color::RGB(41, 35, 29), Color::RGB(229, 218, 201), Color::RGB(57, 48, 39),
            Color::RGB(169, 154, 135), Color::RGB(221, 179, 110), Color::RGB(134, 191, 192), Color::RGB(187, 161, 188),
            Color::RGB(155, 189, 146), Color::RGB(225, 109, 96), Color::RGB(190, 102, 87)};
    }
    return *colors;
}

TuiTone packet_tone(TuiPacketFamily family) {
    switch (family) {
        case TuiPacketFamily::Movement:
            return TuiTone::Field;
        case TuiPacketFamily::Entity:
            return TuiTone::Overlap;
        case TuiPacketFamily::Inventory:
            return TuiTone::Value;
        case TuiPacketFamily::Chat:
            return TuiTone::Modified;
        case TuiPacketFamily::World:
            return TuiTone::Type;
        default:
            return TuiTone::Muted;
    }
}

Element styled_line(const string& contents, const vector<TuiTextRange>& ranges, const vector<TuiStyledRange>& styles, bool investigation) {
    if (contents.empty() || (ranges.empty() && styles.empty())) {
        return text(contents);
    }
    vector<size_t> boundaries{0, contents.size()};
    const auto add_boundary = [&](size_t offset, size_t length) {
        const size_t start = min(offset, contents.size());
        boundaries.push_back(start);
        boundaries.push_back(start + min(length, contents.size() - start));
    };
    for (const auto& range : ranges) {
        add_boundary(range.offset, range.length);
    }
    for (const auto& style : styles) {
        add_boundary(style.offset, style.length);
    }
    std::ranges::sort(boundaries);
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());
    Elements fragments;
    for (size_t index = 1; index < boundaries.size(); ++index) {
        const size_t start = boundaries[index - 1];
        auto fragment = text(contents.substr(start, boundaries[index] - start));
        optional<TuiTone> tone;
        for (const auto& style : styles) {
            if (start >= style.offset && start - style.offset < style.length) {
                tone = style.tone;
            }
        }
        if (tone) {
            fragment = fragment | color(tui_tone_color(*tone));
        }
        for (const auto& range : ranges) {
            if (start >= range.offset && start - range.offset < range.length) {
                fragment = investigation ? fragment | bold | underlined | bgcolor(tui_colors().selection) : fragment | bold | inverted;
                break;
            }
        }
        fragments.push_back(fragment);
    }
    return hbox(fragments);
}

Element panel_view(const TuiPanel& panel, size_t columns, size_t rows, TuiPanelArea* area, bool investigation) {
    const bool text_area = panel.text_area || (panel.caret.has_value() && !panel.viewport_owned);
    const size_t heading_rows = !panel.heading.empty() && rows > 1 ? 1 : 0;
    const size_t visible = rows > heading_rows ? rows - heading_rows : 1;
    const bool scrollbar = (tui_selectable_list(panel) || panel.viewport_owned) && panel.total_rows.value_or(panel.lines.size()) > visible;
    const size_t content_columns = columns > 1 && scrollbar ? columns - 1 : columns;
    const size_t width = text_area ? content_columns : std::max(content_columns, PANEL_BORDER_COLUMNS + 1) - PANEL_BORDER_COLUMNS;
    vector<string> wrapped;
    vector<size_t> source_rows;
    vector<vector<TuiTextRange>> wrapped_highlights;
    vector<vector<TuiStyledRange>> wrapped_styles;
    if (panel.wrap) {
        for (size_t row = 0; row < panel.lines.size(); ++row) {
            const auto& line = panel.lines[row];
            const auto safe = terminal_text(line, MAXIMUM_PANEL_LINE_CHARACTERS);
            if (safe.empty()) {
                if (!panel.field_paths.empty() || panel.divider_row) {
                    source_rows.push_back(row);
                }
                wrapped.emplace_back();
                wrapped_highlights.emplace_back();
                wrapped_styles.emplace_back();
            } else {
                const auto parts = wrap_terminal_lines(safe, width);
                size_t first = 0;
                for (const auto& part : parts) {
                    if (!panel.field_paths.empty() || panel.divider_row) {
                        source_rows.push_back(row);
                    }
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
                    auto& styles = wrapped_styles.emplace_back();
                    if (row < panel.styles.size()) {
                        for (const auto& style : panel.styles[row]) {
                            const size_t start = min(style.offset, safe.size());
                            const size_t end = start + min(style.length, safe.size() - start);
                            const size_t selected = std::max(start, first);
                            const size_t last = min(end, first + part.size());
                            if (selected < last) {
                                styles.push_back({selected - first, last - selected, style.tone});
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
    const auto& styles = panel.wrap ? wrapped_styles : panel.styles;
    const size_t count = panel.total_rows.value_or(lines.size());
    const size_t first = tui_list_first_row(panel, visible, count);
    Elements content;
    for (size_t row = first >= panel.line_offset ? first - panel.line_offset : 0; row < lines.size() && row + panel.line_offset - first < visible; ++row) {
        const auto contents = terminal_text(lines[row], width);
        auto row_styles = row < styles.size() ? styles[row] : vector<TuiStyledRange>{};
        if (panel.packet_colors && !panel.wrap && !text_area && row < panel.packet_labels.size() && panel.packet_labels[row]) {
            const auto& label = *panel.packet_labels[row];
            if (label.family != TuiPacketFamily::Other) {
                row_styles.push_back({label.offset, label.length, packet_tone(label.family)});
            }
        }
        const auto row_highlights = row < highlights.size() ? highlights[row] : vector<TuiTextRange>{};
        auto line = styled_line(contents, row_highlights, row_styles, investigation);
        const size_t source_row = panel.wrap && row < source_rows.size() ? source_rows[row] : row;
        if (panel.divider_row == source_row) {
            line = hbox({text(contents), text(" "), separator() | flex}) | color(tui_tone_color(TuiTone::Muted));
        }
        if (panel.highlight_selected_row && panel.selected && row + panel.line_offset == *panel.selected && !text_area) {
            line = hbox({line, filler()}) | bold | bgcolor(tui_colors().selection);
        }
        content.push_back(line);
    }
    if (content.empty()) {
        content.push_back(text("No entries.") | dim);
    }
    content.push_back(filler());
    auto body = vbox(content);
    if (area) {
        area->source_rows = move(source_rows);
        area->first_row = first;
        area->visible_rows = min(visible, count > first ? count - first : 0);
        area->maximum_offset = count > visible ? count - visible : 0;
        body = body | reflect(area->box);
    }
    if (scrollbar) {
        const size_t thumb_rows = std::max(size_t{1}, visible * visible / count);
        const size_t thumb_start = first * (visible - thumb_rows) / (count - visible);
        Elements track;
        const bool ascii = ftxui::Terminal::GetQuirks().ComponentAscii();
        for (size_t row = 0; row < visible; ++row) {
            const bool thumb = row >= thumb_start && row - thumb_start < thumb_rows;
            track.push_back(text(thumb ? (ascii ? "#" : "┃") : (ascii ? ":" : "│")) |
                color(tui_tone_color(thumb ? TuiTone::Value : TuiTone::Muted)));
        }
        auto bar = vbox(track) | size(ftxui::WIDTH, ftxui::EQUAL, 1);
        if (area) {
            area->thumb_start = thumb_start;
            area->thumb_rows = thumb_rows;
            area->track_rows = visible;
            bar = bar | reflect(area->scrollbar);
        }
        body = hbox({body | flex, bar});
    }
    if (heading_rows) {
        body = vbox({text(terminal_text(panel.heading, width)) | color(tui_tone_color(TuiTone::Muted)), body | flex});
    }
    string title_text = panel.title + (panel.paused ? " | Paused" : "");
    if (investigation && panel.focused) {
        title_text = string(ftxui::Terminal::GetQuirks().ComponentAscii() ? "> " : "▸ ") + title_text;
    }
    auto title = text(terminal_text(title_text, width)) | bold | color(panel.paused ? tui_tone_color(TuiTone::Error) : investigation ? tui_tone_color(panel.focused ? TuiTone::Accent : TuiTone::Muted) : tui_colors().accent);
    if (investigation && panel.focused) {
        title = title | underlined;
    }
    if (text_area) {
        return vbox({title, separator(), body | flex}) | size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(columns)) | flex;
    }
    return window(title, body | color(tui_colors().foreground)) | color(tui_tone_color(panel.paused ? TuiTone::Error : TuiTone::Muted)) | size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(columns)) | flex;
}

}

Color tui_tone_color(TuiTone tone) {
    const auto& colors = tui_colors();
    switch (tone) {
        case TuiTone::Data:
            return colors.foreground;
        case TuiTone::Muted:
            return colors.muted;
        case TuiTone::Accent:
        case TuiTone::Modified:
            return colors.accent;
        case TuiTone::Field:
            return colors.field;
        case TuiTone::Type:
            return colors.type;
        case TuiTone::Value:
            return colors.value;
        case TuiTone::Error:
            return colors.error;
        case TuiTone::Overlap:
            return colors.secondary;
    }
    return colors.foreground;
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

size_t TuiPanelArea::scrollbar_offset(int y, int grab) const {
    const auto travel = track_rows > thumb_rows ? track_rows - thumb_rows : 0;
    if (!travel) {
        return 0;
    }
    const auto position = std::clamp(y - scrollbar.y_min - grab, 0, static_cast<int>(travel));
    return static_cast<size_t>(position) * maximum_offset / travel;
}

namespace {

string list_row_identity(const TuiPanel& panel, size_t index) {
    if (index < panel.row_keys.size()) {
        return panel.row_keys[index];
    }
    const auto& row = panel.lines[index];
    return row.starts_with("> ") || row.starts_with("  ") ? row.substr(2) : row;
}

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
    if (panel.selected && state.selected != panel.selected && (panel.total_rows || (*panel.selected >= panel.line_offset &&
        *panel.selected - panel.line_offset < panel.lines.size() && list_row_identity(panel, *panel.selected - panel.line_offset) != state.selected_row))) {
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
        ? list_row_identity(panel, *panel.selected - panel.line_offset) : string{};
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
            const auto position = static_cast<long long>(start_offset) +
                static_cast<long long>(mouse.y - start_y) * static_cast<long long>(area.maximum_offset) / static_cast<long long>(travel);
            offset = static_cast<size_t>(std::clamp(position, 0LL, static_cast<long long>(area.maximum_offset)));
        }
        return true;
    }
    if (area.track_rows && area.scrollbar.Contain(mouse.x, mouse.y) && mouse.button == ftxui::Mouse::Left && mouse.motion == ftxui::Mouse::Pressed) {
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

void TuiListViewports::clear() {
    lists.clear();
}

void TuiListViewports::cancel_drag() {
    for (auto& [key, state] : lists) {
        state.drag.cancel();
    }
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

Element tui_shell(Element contents) {
    return contents | color(tui_colors().foreground) | bgcolor(tui_colors().background);
}

Element tui_page_body(const TuiPage& page, size_t columns, size_t rows, TuiPageAreas* areas, Element context_actions) {
    TuiPanelArea* primary_area = nullptr;
    TuiPanelArea* secondary_area = nullptr;
    if (areas) {
        *areas = {};
        primary_area = &areas->primary;
        secondary_area = &areas->secondary;
    }
    Elements content{text(terminal_text(page.title, columns)) | bold | color(tui_colors().accent)};
    for (size_t row = 0; row < page.status.size(); ++row) {
        auto line = text(terminal_text(page.status[row], columns));
        line = line | color(tui_tone_color(row < page.status_tones.size() ? page.status_tones[row] : TuiTone::Muted));
        if (row < page.status_tones.size() && page.status_tones[row] == TuiTone::Error) {
            line = line | bold;
        }
        content.push_back(line);
    }
    if (context_actions) {
        content.push_back(context_actions);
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
        auto primary = panel_view(page.primary, columns, primary_rows, primary_area, page.investigation) |
            size(ftxui::HEIGHT, ftxui::EQUAL, static_cast<int>(primary_rows + PANEL_BORDER_ROWS));
        auto secondary = panel_view(page.secondary, columns, std::max(size_t{1}, panel_rows - primary_rows), secondary_area, page.investigation);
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
        auto primary = panel_view(page.primary, primary_columns, panel_rows, primary_area, page.investigation);
        auto secondary = panel_view(page.secondary, columns - primary_columns, panel_rows, secondary_area, page.investigation);
        if (areas) {
            primary = primary | reflect(areas->primary_frame);
            secondary = secondary | reflect(areas->secondary_frame);
        }
        content.push_back(hbox({primary, secondary}) | flex);
    } else if (page.primary.compact) {
        size_t lines = page.primary.heading.empty() ? 0 : 1;
        for (const auto& line : page.primary.lines) {
            lines += page.primary.wrap ? std::max(size_t{1}, wrap_terminal_lines(line, columns > 2 ? columns - 2 : 1).size()) : 1;
        }
        const size_t height = min(panel_rows, std::max(size_t{1}, lines));
        content.push_back(panel_view(page.primary, columns, height, primary_area, page.investigation) |
            size(ftxui::HEIGHT, ftxui::EQUAL, static_cast<int>(height + PANEL_BORDER_ROWS)));
        content.push_back(filler());
    } else {
        content.push_back(panel_view(page.primary, columns, panel_rows, primary_area, page.investigation) | flex);
    }
    if (!page.message.empty()) {
        auto message = text(terminal_text(page.message, columns)) | color(tui_tone_color(page.message_tone));
        if (page.message_tone == TuiTone::Error) {
            message = message | bold;
        }
        content.push_back(message);
    }
    if (!page.prompt.empty()) {
        content.push_back(text(terminal_text(page.prompt, columns)) | bold | color(tui_colors().foreground) | bgcolor(tui_colors().surface) | underlined);
    }
    for (const auto& line : page.shortcuts) {
        content.push_back(text(terminal_text(line, columns)) | color(tui_tone_color(TuiTone::Muted)));
    }
    return tui_shell(vbox(content));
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
    TuiActionBar context_actions([](unsigned char) {});
    if (page.sections_after_status) {
        context_actions.set(page.sections);
    }
    const auto action_rows = context_actions.rows(columns);
    Render(screen, tui_page_body(page, columns, rows > action_rows ? rows - action_rows : 1, areas, context_actions.render(columns)));
    return screen.ToString();
}

Element tui_button_label(const EntryState& state, bool selected, bool dangerous) {
    string contents = " " + state.label + " ";
    if (selected) {
        contents = '[' + state.label + ']';
    }
    if (dangerous) {
        auto label = text(contents) | bold | color(tui_tone_color(TuiTone::Error)) | bgcolor(tui_colors().surface);
        return state.focused ? label | underlined | bgcolor(tui_colors().selection) : label;
    }
    auto label = text(contents) | color(tui_tone_color(TuiTone::Muted)) | bgcolor(tui_colors().surface);
    if (state.focused) {
        return text(contents) | bold | underlined | color(tui_colors().accent) | bgcolor(tui_colors().selection);
    }
    if (selected) {
        return text(contents) | bold | color(tui_tone_color(TuiTone::Accent)) | bgcolor(tui_colors().surface);
    }
    return label;
}

ButtonOption tui_button_style() {
    ButtonOption style;
    style.transform = [](const EntryState& state) {
        return tui_button_label(state, true);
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
        const size_t button_width = static_cast<size_t>(std::max(0, string_width(label))) + 2;
        if (width && width + 1 + button_width > columns) {
            ++count;
            width = 0;
        }
        width += button_width + (width ? 1 : 0);
    }
    return count;
}

Element tui_button_rows(const vector<Component>& buttons, const vector<string>& labels, size_t columns) {
    Elements rows;
    Elements current;
    size_t width = 0;
    for (size_t index = 0; index < buttons.size(); ++index) {
        const size_t button_width = static_cast<size_t>(std::max(0, string_width(labels[index]))) + 2;
        if (width && width + 1 + button_width > columns) {
            rows.push_back(hbox(current));
            current.clear();
            width = 0;
        }
        if (!current.empty()) {
            current.push_back(text(" "));
        }
        current.push_back(buttons[index]->Render());
        width += button_width + (width ? 1 : 0);
    }
    if (!current.empty()) {
        rows.push_back(hbox(current));
    }
    return vbox(rows) | color(tui_tone_color(TuiTone::Muted)) | bgcolor(tui_colors().surface);
}

TuiActionBar::TuiActionBar(std::function<void(unsigned char)> activate) : activate(move(activate)), controls(Horizontal({})) {
}

void TuiActionBar::set(const vector<TuiAction>& next, bool next_toolbar) {
    if (actions == next && toolbar == next_toolbar) {
        return;
    }
    std::optional<TuiAction> focused;
    for (size_t index = 0; index < buttons.size(); ++index) {
        if (focus_valid && buttons[index]->Focused()) {
            focused = actions[index];
            break;
        }
    }
    focus_valid = false;
    actions = next;
    toolbar = next_toolbar;
    buttons.clear();
    labels.clear();
    controls->DetachAllChildren();
    for (const auto& action : actions) {
        Component button;
        if (action.enabled) {
            auto style = tui_button_style();
            style.transform = [active = action.active, dangerous = action.dangerous, primary = action.primary || action.key == '\r', framed = toolbar](const EntryState& state) {
                auto label = tui_button_label(state, active || framed, dangerous);
                if (primary && !dangerous && !state.focused) {
                    label = label | bold | color(tui_tone_color(TuiTone::Value));
                }
                return label;
            };
            button = Button(action.label, [this, value = action.key] { activate(value); }, style);
        } else {
            button = Renderer([label = action.label, framed = toolbar] { return text(framed ? '[' + label + ']' : ' ' + label + ' ') | color(tui_tone_color(TuiTone::Muted)) | bgcolor(tui_colors().surface) | dim; });
        }
        buttons.push_back(button);
        labels.push_back(action.label);
        controls->Add(button);
        if (focused && action.enabled && action.key == focused->key && action.label == focused->label) {
            button->TakeFocus();
            focus_valid = true;
        }
    }
}

void TuiActionBar::focus_next(bool reverse, bool from_start) {
    if (buttons.empty()) {
        return;
    }
    size_t start = reverse ? 0 : buttons.size() - 1;
    for (size_t index = 0; index < buttons.size(); ++index) {
        if (!from_start && buttons[index]->Focused()) {
            start = index;
            break;
        }
    }
    for (size_t step = 1; step <= buttons.size(); ++step) {
        const auto index = reverse ? (start + buttons.size() - step) % buttons.size() : (start + step) % buttons.size();
        if (buttons[index]->Focusable()) {
            buttons[index]->TakeFocus();
            focus_valid = true;
            return;
        }
    }
}

bool TuiActionBar::activate_focused() {
    return focus_valid && controls->OnEvent(ftxui::Event::Return);
}

size_t TuiActionBar::rows(size_t columns) const {
    return tui_button_row_count(labels, columns);
}

Element TuiActionBar::render(size_t columns) const {
    return tui_button_rows(buttons, labels, columns);
}

Element TuiActionBar::render_vertical() const {
    Elements rows;
    for (const auto& button : buttons) {
        rows.push_back(button->Render());
    }
    return vbox(rows);
}

TuiContextMenu::TuiContextMenu(std::function<void(unsigned char)> activate)
    : actions([this, activate = std::move(activate)](unsigned char value) {
        close();
        activate(value);
    }) {
}

void TuiContextMenu::open(const vector<TuiAction>& items, int next_x, int next_y) {
    actions.set(items, true);
    count = items.size();
    width = 0;
    for (const auto& action : items) {
        width = std::max(width, static_cast<size_t>(std::max(0, string_width(action.label))) + 4);
    }
    x = next_x;
    y = next_y;
    opened = !items.empty();
    actions.focus_next(false, true);
}

void TuiContextMenu::close() {
    opened = false;
}

bool TuiContextMenu::visible() const {
    return opened;
}

void TuiContextMenu::key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE || value == TERMINAL_KEY_ACTIONS) {
        close();
    } else if (value == '\r' || value == '\n') {
        actions.component()->OnEvent(ftxui::Event::Return);
    } else if (value == 'j' || value == '\t') {
        actions.focus_next();
    } else if (value == 'k') {
        actions.focus_next(true);
    }
}

void TuiContextMenu::escape(string_view sequence) {
    if (const auto step = terminal_vertical_step(sequence)) {
        actions.focus_next(*step < 0);
    } else if (sequence == "\x1b[Z") {
        actions.focus_next(true);
    } else {
        close();
    }
}

void TuiContextMenu::mouse(const ftxui::Mouse& mouse, string_view sequence) {
    if (!box.Contain(mouse.x, mouse.y)) {
        if (mouse.motion == ftxui::Mouse::Pressed) {
            close();
        }
        return;
    }
    actions.component()->OnEvent(ftxui::Event::Mouse(sequence, mouse));
}

Element TuiContextMenu::render(Element background, size_t columns, size_t rows) {
    if (!opened || !columns || !rows) {
        return background;
    }
    const auto menu_width = std::min(width, columns);
    const auto menu_height = std::min(count + 2, rows);
    const auto left = std::clamp(x, 0, static_cast<int>(columns - menu_width));
    const auto top = std::clamp(y, 0, static_cast<int>(rows - menu_height));
    auto menu = window(text("Actions"), actions.render_vertical() | ftxui::yframe | ftxui::vscroll_indicator) | color(tui_tone_color(TuiTone::Accent)) | bgcolor(tui_colors().surface) | ftxui::clear_under |
        size(ftxui::WIDTH, ftxui::EQUAL, static_cast<int>(menu_width)) | size(ftxui::HEIGHT, ftxui::EQUAL, static_cast<int>(menu_height)) | reflect(box);
    auto overlay = vbox({ftxui::emptyElement() | size(ftxui::HEIGHT, ftxui::EQUAL, top),
        hbox({ftxui::emptyElement() | size(ftxui::WIDTH, ftxui::EQUAL, left), menu, filler()}), filler()});
    return ftxui::dbox({background, overlay});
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
