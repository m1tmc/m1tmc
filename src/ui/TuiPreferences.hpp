// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/localization/Localization.hpp"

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
    std::string_view label_key;
    bool supports_panes = true;
};

inline constexpr std::array<TuiPaneView, 16> TUI_PANE_VIEWS{{
    {"packets.live", "tui.preferences.packets_live"},
    {"repeater", "tui.preferences.repeater"},
    {"intercept", "tui.preferences.interception"},
    {"entities", "tui.preferences.entities"},
    {"server", "tui.preferences.server"},
    {"scripts", "tui.preferences.scripts"},
    {"runs", "tui.preferences.runs"},
    {"status", "tui.preferences.status", false},
    {"logs", "tui.preferences.logs"},
    {"packets.catalog", "tui.preferences.packets_catalog"},
    {"packets.hidden", "tui.preferences.packets_hidden_types"},
    {"packets.watched", "tui.preferences.packets_watched_traffic"},
    {"packets.watchlist", "tui.preferences.packets_watchlist"},
    {"packets.pins", "tui.preferences.packets_pins"},
    {"packets.filters", "tui.preferences.packets_filters"},
    {"bytes", "tui.preferences.byte_inspector"}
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
    std::string language = "en";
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
