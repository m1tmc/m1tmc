// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

namespace m1tmc {

using std::size_t;
using std::string_view;

TuiPacketFamily tui_packet_family(string_view name) {
    if (name == "handshake" || name.starts_with("login_") || name.starts_with("encryption_") || name == "set_compression" || name.contains("configuration") ||
        name == "keep_alive" || name.starts_with("ping") || name.starts_with("pong") || name.contains("disconnect") || name == "bundle_delimiter" ||
        name.starts_with("status_") || name == "transfer") {
        return TuiPacketFamily::Connection;
    }
    if (name.contains("chat") || name.contains("message") || name.contains("title") || name == "action_bar" || name == "playerlist_header") {
        return TuiPacketFamily::Chat;
    }
    if (name.contains("inventory") || name.contains("window") || name.contains("slot") || name.contains("equipment") || name.contains("trade") ||
        name.contains("craft") || name.contains("recipe") || name.starts_with("container_") || name == "cursor_item") {
        return TuiPacketFamily::Inventory;
    }
    if (name == "position" || name == "position_look" || name == "look" || name == "flying" || name == "teleport_confirm" || name == "vehicle_move" ||
        name == "steer_vehicle" || name.starts_with("player_position") || name.starts_with("move_player")) {
        return TuiPacketFamily::Movement;
    }
    if (name.starts_with("entity") || name.starts_with("spawn_") || name.starts_with("named_entity") || name.starts_with("player_info") ||
        name == "player_remove" || name == "collect" || name == "boss_bar" || name == "camera" || name == "mount") {
        return TuiPacketFamily::Entity;
    }
    if (name.contains("chunk") || name.contains("block") || name.contains("world") || name.contains("light") || name.contains("biome") ||
        name.contains("explosion") || name.contains("sound") || name.contains("particle") || name == "update_time" || name == "game_state_change") {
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

}
