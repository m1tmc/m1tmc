// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiPreferences.hpp"

#include "ui/localization/Localization.hpp"

#include "platform/Files.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <fstream>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::ifstream;
using std::optional;
using std::size_t;
using std::string;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_PREFERENCE_BYTES = 16384;
constexpr size_t MAXIMUM_PANE_VIEWS = 32;

bool valid_percent(optional<size_t> value) {
    return !value || (*value >= MINIMUM_PANE_PERCENT && *value <= MAXIMUM_PANE_PERCENT);
}

bool valid_view(const string& name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }

    for (const unsigned char character : name) {
        if (character < ' ' || character > '~') {
            return false;
        }
    }

    return true;
}

}

expected<optional<size_t>, string> parse_tui_pane_percent(std::string_view text) {
    if (text.empty() || text == "auto") {
        return optional<size_t>{};
    }

    size_t percent = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), percent);

    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !valid_percent(percent)) {
        return unexpected(community_messages().text("tui.preferences.enter_a_whole_percentage_from_10_to_90_or"));
    }

    return optional<size_t>{percent};
}

path default_tui_preferences_path() {
    const auto directory = configuration_directory();

    return directory.empty() ? path{} : directory / "workbench.json";
}

expected<TuiPreferences, string> load_tui_preferences(const path& file) {
    std::error_code error;

    if (file.empty()) {
        return TuiPreferences{};
    }

    const bool exists = std::filesystem::exists(file, error);

    if (error) {
        return unexpected(community_messages().text("tui.preferences.could_not_read_workbench_preferences", {{"error_message", error.message()}}));
    }

    if (!exists) {
        return TuiPreferences{};
    }

    const auto size = std::filesystem::file_size(file, error);

    if (error || size > MAXIMUM_PREFERENCE_BYTES) {
        return unexpected(community_messages().text("tui.preferences.workbench_preferences_must_be_a_readable_file_within_16"));
    }

    ifstream input(file, std::ios::binary);
    string text(MAXIMUM_PREFERENCE_BYTES + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(input.gcount()));

    if (
        input.bad() ||
        (!input.eof() && input.fail()) ||
        text.empty() ||
        text.size() > MAXIMUM_PREFERENCE_BYTES
    ) {
        return unexpected(community_messages().text("tui.preferences.could_not_read_workbench_preferences_2"));
    }

    try {
        const auto document = json::parse(text);

        if (!document.is_object() || document.at("version") != 1) {
            return unexpected(community_messages().text("tui.preferences.workbench_preferences_use_an_invalid_or_unsupported_format"));
        }

        TuiPreferences preferences;
        preferences.packet_colors = document.value("packet_colors", true);
        preferences.language = document.value("language", std::string("en"));

        if (!Localization::valid_language(preferences.language)) {
            return unexpected(community_messages().text("tui.preferences.invalid_language"));
        }

        const auto panes = document.value("panes", json::object());

        if (!panes.is_object() || panes.size() > MAXIMUM_PANE_VIEWS) {
            return unexpected(community_messages().text("tui.preferences.invalid_workbench_pane_preferences"));
        }

        for (const auto& [name, value] : panes.items()) {
            if (!valid_view(name) || !value.is_object()) {
                return unexpected(community_messages().text("tui.preferences.invalid_workbench_pane_preferences"));
            }

            TuiPaneSize size;

            for (const auto& [key, number] : value.items()) {
                if (
                    (key != "width_percent" && key != "height_percent") ||
                    !number.is_number_unsigned() ||
                    !valid_percent(number.get<size_t>())
                ) {
                    return unexpected(community_messages().text("tui.preferences.pane_proportions_must_be_integers_from_10_to_90"));
                }

                const auto percent = number.get<size_t>();

                if (key == "width_percent") {
                    size.width_percent = percent;
                } else {
                    size.height_percent = percent;
                }
            }

            preferences.panes.emplace(name, size);
        }

        return preferences;
    } catch (const json::exception&) {
        return unexpected(community_messages().text("tui.preferences.workbench_preferences_contain_invalid_json_or_values"));
    }
}

expected<void, string> save_tui_preferences(const path& file, const TuiPreferences& preferences) {
    if (file.empty()) {
        return unexpected(community_messages().text("tui.preferences.no_configuration_directory_is_available"));
    }

    if (preferences.panes.size() > MAXIMUM_PANE_VIEWS) {
        return unexpected(community_messages().text("tui.preferences.too_many_saved_pane_views"));
    }

    if (!Localization::valid_language(preferences.language)) {
        return unexpected(community_messages().text("tui.preferences.invalid_language"));
    }

    json document{{"version", 1}, {"packet_colors", preferences.packet_colors}, {"panes", json::object()}, {"language", preferences.language}};

    for (const auto& [name, size] : preferences.panes) {
        if (!valid_view(name) || !valid_percent(size.width_percent) || !valid_percent(size.height_percent)) {
            return unexpected(community_messages().text("tui.preferences.invalid_pane_preferences_were_not_saved"));
        }

        auto& pane = document["panes"][name] = json::object();

        if (size.width_percent) {
            pane["width_percent"] = *size.width_percent;
        }

        if (size.height_percent) {
            pane["height_percent"] = *size.height_percent;
        }
    }

    const string data = document.dump(2) + '\n';

    return atomic_save(file, data);
}

}
