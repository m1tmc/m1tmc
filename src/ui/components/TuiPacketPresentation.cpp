// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/PacketFieldMap.hpp"

#include <set>

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;

TuiPacketFamily tui_packet_family(string_view name) {
    if (
        name == "handshake" ||
        name.starts_with("login_") ||
        name.starts_with("encryption_") ||
        name == "set_compression" ||
        name.contains("configuration") ||
        name == "keep_alive" ||
        name.starts_with("ping") ||
        name.starts_with("pong") ||
        name.contains("disconnect") ||
        name == "bundle_delimiter" ||
        name.starts_with("status_") ||
        name == "transfer"
    ) {
        return TuiPacketFamily::Connection;
    }

    if (
        name.contains("chat") ||
        name.contains("message") ||
        name.contains("title") ||
        name == "action_bar" ||
        name == "playerlist_header"
    ) {
        return TuiPacketFamily::Chat;
    }

    if (
        name.contains("inventory") ||
        name.contains("window") ||
        name.contains("slot") ||
        name.contains("equipment") ||
        name.contains("trade") ||
        name.contains("craft") ||
        name.contains("recipe") ||
        name.starts_with("container_") ||
        name == "cursor_item"
    ) {
        return TuiPacketFamily::Inventory;
    }

    if (
        name == "position" ||
        name == "position_look" ||
        name == "look" ||
        name == "flying" ||
        name == "teleport_confirm" ||
        name == "vehicle_move" ||
        name == "steer_vehicle" ||
        name.starts_with("player_position") ||
        name.starts_with("move_player")
    ) {
        return TuiPacketFamily::Movement;
    }

    if (
        name.starts_with("entity") ||
        name.starts_with("spawn_") ||
        name.starts_with("named_entity") ||
        name.starts_with("player_info") ||
        name == "player_remove" ||
        name == "collect" ||
        name == "boss_bar" ||
        name == "camera" ||
        name == "mount"
    ) {
        return TuiPacketFamily::Entity;
    }

    if (
        name.contains("chunk") ||
        name.contains("block") ||
        name.contains("world") ||
        name.contains("light") ||
        name.contains("biome") ||
        name.contains("explosion") ||
        name.contains("sound") ||
        name.contains("particle") ||
        name == "update_time" ||
        name == "game_state_change"
    ) {
        return TuiPacketFamily::World;
    }

    return TuiPacketFamily::Other;
}

void tui_highlight_packet(TuiPanel& panel, size_t row, string_view name) {
    if (row >= panel.lines.size() || name.empty()) {
        return;
    }

    const auto offset = panel.lines[row].rfind(name);

    if (offset == string_view::npos) {
        return;
    }

    panel.packet_labels.resize(panel.lines.size());
    panel.packet_labels[row] = TuiPacketLabel{offset, name.size(), tui_packet_family(name)};
}

std::vector<TuiStyledRange> tui_packet_field_styles(string_view line, TuiTone name_tone) {
    const auto value = line.find(": ");
    const auto type = line.rfind(" [");

    if (value != string::npos && type != string::npos && value < type) {
        return {
            {0, value, TuiTone::Field},
            {value + 2, type - value - 2, TuiTone::Value},
            {type, line.size() - type, TuiTone::Type}
        };
    }

    if (line.starts_with("Structure: ")) {
        TuiTone tone = TuiTone::Modified;

        if (line.contains("malformed")) {
            tone = TuiTone::Error;
        } else if (line.contains("fully decoded")) {
            tone = TuiTone::Value;
        }

        return {{0, line.size(), tone}};
    }

    if (line.starts_with("Name: ")) {
        return {{6, line.size() - 6, name_tone}};
    }

    return {};
}

TuiPanel tui_packet_details(const MinecraftPacket& packet, const PacketContext& context) {
    TuiPanel panel;
    panel.title = community_messages().text("tui.packetpresentation.packet_fields");

    const auto name = packet_name(packet, context);
    const auto description = community_messages().text("cli.packet.name", {{"name", name}});
    panel.lines = wrap_terminal_lines(description, 4096);

    for (const auto& line : panel.lines) {
        const auto offset = line.find(name);
        panel.styles.push_back(offset == string::npos ? std::vector<TuiStyledRange>{} : std::vector<TuiStyledRange>{{offset, name.size(), TuiTone::Field}});
    }

    const auto decoded = decode_packet_structure(packet, context);
    bool structure = true;

    for (const auto& raw : wrap_terminal_lines(describe_packet_structure(decoded, packet.payload.size(), {}, false), 4096)) {
        const auto line = terminal_text(raw, 4096);
        panel.lines.push_back(line);
        auto& styles = panel.styles.emplace_back();
        styles = tui_packet_field_styles(line);

        if (structure) {
            const auto tone = decoded.status == StructuredDecodeStatus::Malformed ? TuiTone::Error : decoded.status == StructuredDecodeStatus::Complete ? TuiTone::Value : TuiTone::Modified;
            styles = {{0, line.size(), tone}};
            structure = false;
        }
    }

    return panel;
}

namespace {

string comparison_text(string_view value) {
    auto text = terminal_text(value, 128);

    if (text.size() < value.size()) {
        text += "...";
    }

    return text;
}

}

TuiPanel tui_packet_comparison(const MinecraftPacket& original, const MinecraftPacket& edited, const PacketContext& context) {
    TuiPanel panel;
    panel.title = community_messages().text("tui.packetpresentation.original_vs_edited");

    if (original.payload == edited.payload) {
        panel.lines = {community_messages().text("tui.packetpresentation.unchanged_payload_bytes", {{"edited_payload_count", to_string(edited.payload.size())}})};
        panel.styles = {{{0, panel.lines.front().size(), TuiTone::Value}}};
        return panel;
    }

    panel.lines.push_back(community_messages().text("tui.packetpresentation.original_b_edited_b", {{"original_payload_count", to_string(original.payload.size())}, {"edited_payload_count", to_string(edited.payload.size())}}));
    const auto before = make_packet_field_map(original, context);
    const auto after = make_packet_field_map(edited, context);
    bool same_layout = before.status == StructuredDecodeStatus::Complete &&
        after.status == StructuredDecodeStatus::Complete &&
        before.fields.size() == after.fields.size();
    std::set<std::string> paths;

    for (size_t index = 0; same_layout && index < before.fields.size(); ++index) {
        same_layout = before.fields[index].path == after.fields[index].path && before.fields[index].type == after.fields[index].type &&
                      paths.insert(before.fields[index].path).second;
    }

    if (same_layout) {
        size_t changed = 0;
        panel.lines.push_back(community_messages().text("tui.packetpresentation.changed_fields"));

        for (size_t index = 0; index < before.fields.size(); ++index) {
            if (before.fields[index].value == after.fields[index].value) {
                continue;
            }

            if (changed < 12) {
                const auto path = comparison_text(before.fields[index].path);
                const auto original_value = comparison_text(before.fields[index].value);
                const auto edited_value = comparison_text(after.fields[index].value);
                panel.lines.push_back(path + ": " + original_value + " -> " + edited_value);
                panel.field_paths.resize(panel.lines.size());
                panel.field_paths.back() = after.fields[index].path;
                panel.styles.resize(panel.lines.size());
                panel.styles.back() = {
                    {0, path.size(), TuiTone::Field},
                    {path.size() + 2, original_value.size(), TuiTone::Overlap},
                    {path.size() + 2 + original_value.size() + 4, edited_value.size(), TuiTone::Value}
                };
            }

            ++changed;
        }

        if (changed > 12) {
            panel.lines.push_back(community_messages().text("tui.packetpresentation.changed_fields_2", {{"changed", to_string(changed - 12)}}));
        } else if (!changed) {
            panel.lines.back() = community_messages().text("tui.packetpresentation.no_decoded_value_changes");
        }
    } else {
        panel.lines.push_back(community_messages().text("tui.packetpresentation.field_layout_unavailable_or_changed_byte_comparison_only"));
    }

    panel.lines.push_back(community_messages().text("tui.packetpresentation.changed_bytes"));
    const auto bytes = wrap_terminal_lines(compare_packet_payloads(original.payload, edited.payload), 4096);
    panel.lines.insert(panel.lines.end(), bytes.begin(), bytes.end());
    panel.styles.resize(panel.lines.size());

    for (size_t row = 0; row < panel.lines.size(); ++row) {
        if (!panel.styles[row].empty()) {
            continue;
        }

        const auto& line = panel.lines[row];
        const auto separator = line.find(": ");
        const auto arrow = line.find(" -> ");

        if (separator != string::npos && arrow != string::npos && separator < arrow) {
            panel.styles[row] = {
                {0, separator, TuiTone::Field},
                {separator + 2, arrow - separator - 2, TuiTone::Overlap},
                {arrow + 4, line.size() - arrow - 4, TuiTone::Value}
            };
        } else {
            panel.styles[row].push_back({0, line.size(), TuiTone::Muted});
        }
    }

    return panel;
}

}
