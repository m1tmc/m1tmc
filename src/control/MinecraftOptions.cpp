// SPDX-License-Identifier: MPL-2.0

#include "control/MinecraftInterface.hpp"

#include "codec/Utf8.hpp"
#include "protocol/data/EffectChoices.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::string;
using std::string_view;

namespace {

void require(bool condition, string_view message) {
    if (!condition) {
        throw std::invalid_argument(string(message));
    }
}

void fields(const json& value, std::initializer_list<string_view> allowed) {
    require(value.is_object(), "Minecraft settings must be an object.");
    for (const auto& [key, unused] : value.items()) {
        if (std::ranges::find(allowed, key) == allowed.end()) {
            throw std::invalid_argument("Unknown Minecraft setting " + key.substr(0, 64) + ".");
        }
    }
}

void choice(const json& value, const auto& choices, string_view message) {
    require(value.is_string() && std::ranges::find(choices, value.get_ref<const string&>()) != std::end(choices), message);
}

void number(const json& value, const char* key, double minimum, double maximum, bool whole = false) {
    if (!value.contains(key)) {
        return;
    }
    const auto& field = value.at(key);
    if (!field.is_number() || (whole && !field.is_number_integer()) ||
        !std::isfinite(field.get<double>()) || field < minimum || field > maximum) {
        throw std::invalid_argument(string("Set ") + key + (whole ? " to a whole number" : "") +
            " between " + json(minimum).dump() + " and " + json(maximum).dump() + ".");
    }
}

void effect_settings(string_view operation, const json& value) {
    if (operation == "particles") {
        fields(value, {"particle", "relative", "x", "y", "z", "count", "spread_x", "spread_y", "spread_z", "velocity", "color", "end_color", "size"});
        require(value.contains("particle") && value.at("particle").is_string(), "Choose a particle.");
        const auto name = value.at("particle").get<string>();
        require(std::ranges::find(minecraft_particles, name, &ParticleChoice::name) != std::end(minecraft_particles), "Choose a supported particle name.");
        number(value, "count", 0, 256, true);
        for (const auto key : {"spread_x", "spread_y", "spread_z"}) {
            number(value, key, -32, 32);
        }
        number(value, "velocity", 0, 4);
        number(value, "size", 0.01, 4);
        for (const auto key : {"color", "end_color"}) {
            if (!value.contains(key)) {
                continue;
            }
            require(value.at(key).is_string(), "Choose a dust color such as #ff8844.");
            const auto color = value.at(key).get<string>();
            require(color.size() == 7 && color.front() == '#' && color.find_first_not_of("0123456789abcdefABCDEF", 1) == string::npos,
                "Choose a dust color such as #ff8844.");
        }
    } else {
        if (operation == "stop_sound") {
            fields(value, {"sound", "category"});
        } else {
            fields(value, {"sound", "category", "relative", "x", "y", "z", "volume", "pitch"});
            number(value, "volume", 0, 4);
            number(value, "pitch", 0.5, 2);
        }
        if (value.contains("category")) {
            choice(value.at("category"), sound_categories, "Choose a Minecraft sound category.");
        }
        require(value.contains("sound") && value.at("sound").is_string(), "Choose a sound.");
        const auto name = value.at("sound").get<string>();
        const auto colon = name.find(':');
        if (colon == string::npos) {
            require(std::ranges::find(minecraft_sounds, name, &SoundChoice::name) != std::end(minecraft_sounds),
                "Choose a listed sound or enter a namespaced sound such as minecraft:block.note_block.harp.");
        } else {
            require(name.size() <= 128 && colon && colon + 1 < name.size() &&
                name.substr(0, colon).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") == string::npos &&
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-", colon + 1) == string::npos, "Use a valid namespaced sound of up to 128 characters.");
        }
    }
    require(!value.contains("relative") || value.at("relative").is_boolean(), "Set relative to true or false.");
    for (const auto key : {"x", "y", "z"}) {
        number(value, key, -30000000, 30000000);
    }
}

void text(const json& value, bool line = false) {
    if (value.is_object()) {
        if (line) {
            fields(value, {"text", "color", "bold", "italic", "value"});
            if (value.contains("value")) {
                text(value.at("value"));
            }
        } else {
            fields(value, {"text", "color", "bold", "italic"});
        }

        if (value.contains("color")) {
            choice(value.at("color"), minecraft_colors, "Choose a standard Minecraft text color.");
        }
        for (const auto key : {"bold", "italic"}) {
            require(!value.contains(key) || value.at(key).is_boolean(), "Bold and italic must be Boolean values.");
        }
        require(value.contains("text"), "Provide text for each Minecraft label.");
    }

    const auto& label = value.is_object() ? value.at("text") : value;
    require(label.is_string() || label.is_number() || label.is_boolean(), "Minecraft text needs a string, number or Boolean value.");
    if (label.is_string()) {
        const auto& input = label.get_ref<const string&>();
        require(input.size() <= 256 && valid_utf8(std::as_bytes(std::span(input))), "Use up to 256 bytes of UTF-8 per Minecraft label.");
        require(input.find_first_of("\r\n") == string::npos && !input.contains("\xc2\xa7"), "Use one line of text and choose formatting separately.");
    }
}

void menu_settings(string_view operation, const json& options) {
    const bool open = operation == "open_menu";
    if (open) {
        fields(options, {"id", "title", "rows", "items", "page"});
        require(options.contains("title") && options.contains("rows") && options.contains("items"), "Choose a title, rows and items.");
        text(options.at("title"));
        number(options, "rows", 1, 6, true);
    } else if (operation == "update_menu") {
        fields(options, {"id", "page", "items"});
        require(options.contains("page") || options.contains("items"), "Choose a page or change at least one slot.");
    } else {
        fields(options, {"id"});
    }
    const auto key = [](const json& value) {
        return value.is_string() && menu_key(value.get_ref<const string&>());
    };
    require(options.contains("id") && key(options.at("id")), "Use 1 to 64 letters, digits, underscores or hyphens for the menu ID.");
    number(options, "page", 1, 16, true);
    if (!options.contains("items")) {
        return;
    }
    const auto& items = options.at("items");
    require(items.is_array() && items.size() <= 128, "Use up to 128 items per menu.");
    std::set<std::pair<int, int>> slots;
    for (const auto& entry : items) {
        fields(entry, {"page", "slot", "item", "count", "name", "description", "action", "value"});
        require(entry.contains("slot") && entry.contains("item") && key(entry.at("item")), "Choose a slot and a Minecraft item name.");
        number(entry, "slot", 0, options.value("rows", 6) * 9 - 1, true);
        number(entry, "page", 1, 16, true);
        number(entry, "count", 1, 64, true);
        require(slots.emplace(entry.value("page", 1), entry.at("slot").get<int>()).second, "Give each menu item its own slot on the page.");
        if (entry.contains("action")) {
            require(key(entry.at("action")), "Use 1 to 64 letters, digits, underscores or hyphens for the action.");
        }
        if (entry.contains("value")) {
            require(entry.contains("action") && key(entry.at("value")), "A click value needs an action and 1 to 64 letters, digits, underscores or hyphens.");
        }
        if (entry.contains("name")) {
            text(entry.at("name"));
        }
        if (entry.contains("description")) {
            const auto& lines = entry.at("description");
            require(lines.is_array() && lines.size() <= 8, "Use up to eight lines per item description.");
            for (const auto& line : lines) {
                text(line);
            }
        }
    }
    require(options.dump().size() <= 32768, "Keep menu settings within 32 KiB.");
}

}

std::expected<void, string> validate_minecraft_options(string_view operation, const json& options) {
    try {
        if (menu_operation(operation)) {
            menu_settings(operation, options);
        } else if (world_visual_operation(operation)) {
            const auto parts = world_visual_parts(operation, options);
            if (!parts) {
                return std::unexpected(parts.error());
            }
            if (options.contains("text")) {
                text(options.at("text"));
            }
            if (options.contains("rows")) {
                for (const auto& row : options.at("rows")) {
                    text(row);
                }
            }
        } else if (operation == "play_sound" || operation == "stop_sound" || operation == "particles") {
            effect_settings(operation, options);
        } else if (operation == "set_time") {
            fields(options, {"ticks"});
            require(options.contains("ticks"), "Choose a time of day in ticks.");
            number(options, "ticks", 0, 23999, true);
        } else if (operation == "set_weather") {
            fields(options, {"weather"});
            require(options.contains("weather"), "Choose clear, rain or thunder.");
            choice(options.at("weather"), weather_types, "Choose clear, rain or thunder.");
        } else if (operation == "restore_time" || operation == "restore_weather") {
            fields(options, {});
        } else if (operation == "sidebar") {
            fields(options, {"title", "lines"});
            require(options.contains("title") && options.contains("lines"), "Provide a sidebar title and lines.");
            text(options.at("title"));
            const auto& lines = options.at("lines");
            require(lines.is_array() && !lines.empty() && lines.size() <= 15, "Use 1 to 15 sidebar lines in display order.");
            for (const auto& line : lines) {
                text(line, true);
            }
        } else if (operation == "boss_bar" || operation == "remove_boss_bar") {
            require(options.contains("id") && options.at("id").is_string(), "Give the boss bar an ID.");
            const auto& id = options.at("id").get_ref<const string&>();
            require(!id.empty() && id.size() <= 64, "Use a boss bar ID of 1 to 64 bytes.");
            if (operation == "remove_boss_bar") {
                fields(options, {"id"});
                return {};
            }

            fields(options, {"id", "text", "progress", "color", "style"});
            require(options.contains("text"), "Provide boss bar text.");
            text(options.at("text"));
            require(options.contains("progress") && options.at("progress").is_number() &&
                options.at("progress") >= 0 && options.at("progress") <= 1, "Boss bar progress must be between 0 and 1.");
            if (options.contains("color")) {
                choice(options.at("color"), boss_colors, "Choose pink, blue, red, green, yellow, purple or white for the boss bar.");
            }
            if (options.contains("style")) {
                choice(options.at("style"), boss_styles, "Choose solid, notched_6, notched_10, notched_12 or notched_20.");
            }
        } else if (operation == "title") {
            fields(options, {"text", "subtitle", "fade_in", "stay", "fade_out"});
            require(options.contains("text"), "Provide title text. Use an empty string for a subtitle alone.");
            text(options.at("text"));
            if (options.contains("subtitle")) {
                text(options.at("subtitle"));
            }
            for (const auto key : {"fade_in", "stay", "fade_out"}) {
                if (options.contains(key)) {
                    const auto& ticks = options.at(key);
                    require(ticks.is_number_integer() && ticks >= 0 && ticks <= 1200, "Use whole title times from 0 to 1200 ticks.");
                }
            }
        } else if (operation == "action_bar") {
            fields(options, {"text"});
            require(options.contains("text"), "Provide action bar text.");
            text(options.at("text"));
        } else if (operation == "remove_sidebar" || operation == "clear_title" || operation == "clear_action_bar") {
            fields(options, {});
        } else {
            return std::unexpected("Unknown Minecraft operation.");
        }
        return {};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

}
