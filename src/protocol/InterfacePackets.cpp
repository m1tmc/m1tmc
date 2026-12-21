// SPDX-License-Identifier: MPL-2.0

#include "protocol/InterfacePackets.hpp"

#include "codec/Binary.hpp"
#include "codec/Utf8.hpp"
#include "codec/VarInt.hpp"
#include "protocol/NbtDocument.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::size_t;
using std::string_view;

namespace {

constexpr int component_objectives = 393;
constexpr int separate_titles = 755;
constexpr string_view codes = "0123456789abcdef";

int index_of(const auto& choices, string_view value) {
    const auto found = std::ranges::find(choices, value);
    if (found == std::end(choices)) {
        throw std::invalid_argument("Unknown Minecraft color or style.");
    }
    return static_cast<int>(found - std::begin(choices));
}

std::string fit(std::string text, size_t limit, bool& shortened) {
    const auto bytes = std::as_bytes(std::span(text));
    size_t position = 0;
    while (position < bytes.size()) {
        const auto start = position;
        const auto scalar = next_utf8(bytes, position);
        if (!scalar) {
            throw std::invalid_argument("Invalid UTF-8 in a Minecraft label.");
        }
        const size_t units = *scalar > 0xffff || *scalar == 0xa7 ? 2 : 1;
        if (units > limit) {
            shortened = true;
            return text.substr(0, start);
        }
        if (*scalar == 0xa7) {
            ++position;
        }
        limit -= units;
    }
    return text;
}

}

void InterfacePackets::packet(string_view name) {
    const auto names = get_play_packet_names({protocol, ProtocolState::Play, PacketDirection::ServerToClient});
    const auto found = std::ranges::find(names, name);
    if (found == names.end()) {
        throw std::invalid_argument("This Minecraft version has no clientbound " + std::string(name) + " packet.");
    }
    packets.emplace_back(static_cast<int>(found - names.begin()), std::vector<std::byte>{});
}

void InterfacePackets::integer(std::int32_t value) {
    const auto bytes = encode_varint(value);
    auto& payload = packets.back().payload;
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

void InterfacePackets::string(string_view value) {
    integer(static_cast<int>(value.size()));
    const auto bytes = std::as_bytes(std::span(value));
    auto& payload = packets.back().payload;
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

std::string InterfacePackets::plain(const json& value) {
    const auto& text = value.is_object() ? value.at("text") : value;
    return text.is_string() ? text.get<std::string>() : text.dump();
}

std::string InterfacePackets::legacy(const json& value) {
    std::string result;
    if (value.contains("color")) {
        result = "\xc2\xa7";
        result += codes[index_of(minecraft_colors, value.at("color").get<std::string>())];
    }
    if (value.contains("bold") && value.at("bold") == true) {
        result += "\xc2\xa7l";
    }
    if (value.contains("italic") && value.at("italic") == true) {
        result += "\xc2\xa7o";
    }
    return result + plain(value);
}

void InterfacePackets::component(const json& value) {
    json content{{"text", plain(value)}};
    for (const auto key : {"color", "bold", "italic"}) {
        if (value.contains(key)) {
            content[key] = value.at(key);
        }
    }

    if (protocol < binary_components) {
        string(content.dump());
        return;
    }

    auto fields = json::array();
    for (const auto& [key, field] : content.items()) {
        if (field.is_boolean()) {
            fields.push_back({{"name", key}, {"type", "byte"}, {"value", field.get<bool>() ? 1 : 0}});
        } else {
            fields.push_back({{"name", key}, {"type", "string"}, {"value", field}});
        }
    }
    const auto bytes = detail::encode_nbt_tag({{"type", "compound"}, {"value", fields}}, false);
    auto& payload = packets.back().payload;
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

void InterfacePackets::objective(string_view id, int mode, const json& title) {
    packet("scoreboard_objective");
    string(id);
    if (protocol < titles) {
        string(mode == 1 ? "" : fit(legacy(title), 32, shortened));
        integer(mode);
        return;
    }

    integer(mode);
    if (mode == 1) {
        return;
    }
    if (protocol < component_objectives) {
        string(fit(legacy(title), 32, shortened));
        string("integer");
    } else {
        component(title);
        integer(0);
        if (protocol >= binary_components) {
            integer(0);
        }
    }
}

std::string InterfacePackets::legacy_entry(const json& line, size_t index) {
    const size_t limit = protocol < titles ? 14 : 38;
    std::string label = legacy(line);
    if (line.contains("value")) {
        const auto& field = line.at("value");
        std::string value = legacy(field);
        if (!field.contains("color") && label.starts_with("\xc2\xa7")) {
            value = "\xc2\xa7r" + value;
        }
        if (detail::nbt_utf16_units(label + " " + value).size() > limit) {
            label = plain(line);
            value = plain(field);
            shortened = true;
        }

        value = fit(value, limit - 1, shortened);
        label = fit(label, limit - 1 - detail::nbt_utf16_units(value).size(), shortened) + " " + value;
    }
    if (label.starts_with('#')) {
        label = "\xc2\xa7r" + label;
    }
    return fit(label, limit, shortened) + "\xc2\xa7" + codes[index];
}

void InterfacePackets::sidebar(string_view id, const json& previous, const json& next) {
    if (next.is_null()) {
        objective(id, 1, {});
        return;
    }

    const auto& lines = next.at("lines");
    bool create = previous.is_null();
    if (!create && protocol < titles && previous.at("lines") != lines) {
        objective(id, 1, {});
        create = true;
    }
    if (create || previous.at("title") != next.at("title")) {
        objective(id, create ? 0 : 2, next.at("title"));
    }

    const size_t old_count = create ? 0 : previous.at("lines").size();
    for (size_t i = 0; i < std::max(old_count, lines.size()); ++i) {
        const auto entry = std::string(id) + "_" + std::to_string(i);
        if (i < old_count) {
            const auto& old = previous.at("lines").at(i);
            if (i < lines.size() && old == lines.at(i)) {
                continue;
            }

            if (protocol < binary_components) {
                const auto before = legacy_entry(old, i);
                if (i < lines.size() && before == legacy_entry(lines.at(i), i)) {
                    continue;
                }
                packet("scoreboard_score");
                string(before);
                integer(1);
                string(id);
            } else if (i >= lines.size()) {
                packet("reset_score");
                string(entry);
                integer(1);
                string(id);
            }
        }
        if (i >= lines.size()) {
            continue;
        }

        const auto& line = lines.at(i);
        const int order = 15 - static_cast<int>(i);
        packet("scoreboard_score");
        if (protocol >= binary_components) {
            string(entry);
            string(id);
            integer(order);
            integer(1);
            component(line);
            integer(1);
            integer(line.contains("value") ? 2 : 0);
            if (line.contains("value")) {
                component(line.at("value"));
            }
        } else {
            string(legacy_entry(line, i));
            integer(0);
            string(id);
            if (protocol < titles) {
                append_fixed_bytes(packets.back().payload, order, 4);
            } else {
                integer(order);
            }
        }
    }
    if (create) {
        packet("scoreboard_display_objective");
        integer(1);
        string(id);
    }
}

void InterfacePackets::boss_bar(string_view uuid, const json& previous, const json& next) {
    const auto start = [&](int action) {
        packet("boss_bar");
        auto& payload = packets.back().payload;
        const auto bytes = std::as_bytes(std::span(uuid));
        payload.insert(payload.end(), bytes.begin(), bytes.end());
        integer(action);
    };

    if (next.is_null()) {
        start(1);
        return;
    }
    const bool create = previous.is_null();
    if (create || previous.at("text") != next.at("text")) {
        start(create ? 0 : 3);
        component(next.at("text"));
    }

    const float progress = next.at("progress").get<float>();
    if (create || previous.at("progress").get<float>() != progress) {
        if (!create) {
            start(2);
        }
        append_fixed_bytes(packets.back().payload, std::bit_cast<std::uint32_t>(progress), 4);
    }

    const auto color = next.value("color", "purple");
    const auto style = next.value("style", "solid");
    if (create || previous.value("color", "purple") != color || previous.value("style", "solid") != style) {
        if (!create) {
            start(4);
        }
        integer(index_of(boss_colors, color));
        integer(index_of(boss_styles, style));
    }
    if (create) {
        integer(0);
    }
}

void InterfacePackets::title_packet(string_view name, int action) {
    if (protocol >= separate_titles) {
        packet(name);
    } else {
        packet("title");
        integer(action);
    }
}

void InterfacePackets::action_bar(const json& text) {
    if (protocol < title_overlay) {
        packet("chat");
        string(json{{"text", legacy(text)}}.dump());
        integer(2);
    } else {
        title_packet("action_bar", 2);
        component(text);
    }
}

void InterfacePackets::title(const json& options) {
    title_time({options.value("fade_in", 10), options.value("stay", 70), options.value("fade_out", 20)});
    title_packet("set_title_subtitle", 1);
    component(options.contains("subtitle") ? options.at("subtitle") : json(""));
    title_packet("set_title_text", 0);
    component(options.at("text"));
}

void InterfacePackets::title_time(const Timing& ticks) {
    title_packet("set_title_time", protocol < title_overlay ? 2 : 3);
    for (const auto value : ticks) {
        append_fixed_bytes(packets.back().payload, value, 4);
    }
}

void InterfacePackets::clear_title() {
    title_packet("clear_titles", protocol < title_overlay ? 3 : 4);
    if (protocol >= separate_titles) {
        integer(0);
    }
}

}
