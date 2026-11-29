// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc {

inline constexpr std::size_t MINIMUM_PANE_PERCENT = 10;
inline constexpr std::size_t MAXIMUM_PANE_PERCENT = 90;

enum class TuiLayoutView {
    Packets,
    Repeater,
    Interception,
    Entities,
    Server,
    Scripts,
    Runs,
    Status,
    Logs,
    Catalog,
    Hidden,
    Watched,
    Watchlist,
    Pins,
    Filters,
    Bytes
};

struct TuiPaneView {
    std::string_view key;
    std::string_view label;
    bool supports_panes = true;
};

inline constexpr std::array<TuiPaneView, 16> TUI_PANE_VIEWS{{
    {"packets.live", "Packets: live"},
    {"repeater", "Repeater"},
    {"intercept", "Interception"},
    {"entities", "Entities"},
    {"server", "Server"},
    {"scripts", "Scripts"},
    {"runs", "Runs"},
    {"status", "Status", false},
    {"logs", "Logs"},
    {"packets.catalog", "Packets: catalog"},
    {"packets.hidden", "Packets: hidden types"},
    {"packets.watched", "Packets: watched traffic"},
    {"packets.watchlist", "Packets: watchlist"},
    {"packets.pins", "Packets: pins"},
    {"packets.filters", "Packets: filters"},
    {"bytes", "Byte inspector"}
}};

inline std::string_view tui_layout_key(TuiLayoutView view) {
    return TUI_PANE_VIEWS[static_cast<std::size_t>(view)].key;
}

struct TuiPaneSize {
    std::optional<std::size_t> width_percent;
    std::optional<std::size_t> height_percent;
    bool operator==(const TuiPaneSize&) const = default;
};

struct TuiPreferences {
    bool packet_colors = true;
    std::map<std::string, TuiPaneSize> panes;
    bool operator==(const TuiPreferences&) const = default;
};

struct TuiPreferencesSnapshot {
    TuiPreferences current;
    std::optional<TuiPreferences> saved;
    std::string error;
};

struct TuiPreferencesAccess {
    std::function<TuiPreferencesSnapshot()> read;
    std::function<std::expected<void, std::string>(const TuiPreferences&)> save;
    std::filesystem::path file;
};

std::expected<std::optional<std::size_t>, std::string> parse_tui_pane_percent(std::string_view text);
std::filesystem::path default_tui_preferences_path();
std::expected<TuiPreferences, std::string> load_tui_preferences(const std::filesystem::path& file);
std::expected<void, std::string> save_tui_preferences(const std::filesystem::path& file, const TuiPreferences& preferences);

}
