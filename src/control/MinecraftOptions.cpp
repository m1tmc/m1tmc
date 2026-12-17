#include "control/MinecraftInterface.hpp"

#include "codec/Utf8.hpp"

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

}

std::expected<void, string> validate_minecraft_options(string_view operation, const json& options) {
    try {
        if (operation == "sidebar") {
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
