// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace m1tmc {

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

std::filesystem::path default_tui_preferences_path();
std::expected<TuiPreferences, std::string> load_tui_preferences(const std::filesystem::path& file);
std::expected<void, std::string> save_tui_preferences(const std::filesystem::path& file, const TuiPreferences& preferences);

}
