#pragma once

#include "protocol/PacketContext.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace m1tmc::v772 {

using std::array;
using std::int32_t;
using std::size_t;
using std::span;
using std::string_view;

inline constexpr array<string_view, 0x86> CLIENTBOUND_PLAY_PACKET_NAMES{
    "bundle_delimiter",
    "spawn_entity",
    "animation",
    "statistics",
    "acknowledge_player_digging",
    "block_break_animation",
    "tile_entity_data",
    "block_action",
    "block_change",
    "boss_bar",
    "difficulty",
    "chunk_batch_finished",
    "chunk_batch_start",
    "chunk_biomes",
    "clear_titles",
    "tab_complete",
    "declare_commands",
    "close_window",
    "window_items",
    "craft_progress_bar",
    "set_slot",
    "cookie_request",
    "set_cooldown",
    "chat_suggestions",
    "custom_payload",
    "damage_event",
    "debug_sample",
    "hide_message",
    "kick_disconnect",
    "profileless_chat",
    "entity_status",
    "sync_entity_position",
    "explosion",
    "unload_chunk",
    "game_state_change",
    "open_horse_window",
    "hurt_animation",
    "initialize_world_border",
    "keep_alive",
    "map_chunk",
    "world_event",
    "world_particles",
    "update_light",
    "login",
    "map",
    "trade_list",
    "rel_entity_move",
    "entity_move_look",
    "move_minecart",
    "entity_look",
    "vehicle_move",
    "open_book",
    "open_window",
    "open_sign_entity",
    "ping",
    "ping_response",
    "craft_recipe_response",
    "abilities",
    "player_chat",
    "end_combat_event",
    "enter_combat_event",
    "death_combat_event",
    "player_remove",
    "player_info",
    "face_player",
    "position",
    "player_rotation",
    "recipe_book_add",
    "recipe_book_remove",
    "recipe_book_settings",
    "entity_destroy",
    "remove_entity_effect",
    "reset_score",
    "remove_resource_pack",
    "add_resource_pack",
    "respawn",
    "entity_head_rotation",
    "multi_block_change",
    "select_advancement_tab",
    "server_data",
    "action_bar",
    "world_border_center",
    "world_border_lerp_size",
    "world_border_size",
    "world_border_warning_delay",
    "world_border_warning_reach",
    "camera",
    "update_view_position",
    "update_view_distance",
    "set_cursor_item",
    "spawn_position",
    "scoreboard_display_objective",
    "entity_metadata",
    "attach_entity",
    "entity_velocity",
    "entity_equipment",
    "experience",
    "update_health",
    "held_item_slot",
    "scoreboard_objective",
    "set_passengers",
    "set_player_inventory",
    "teams",
    "scoreboard_score",
    "simulation_distance",
    "set_title_subtitle",
    "update_time",
    "set_title_text",
    "set_title_time",
    "entity_sound_effect",
    "sound_effect",
    "start_configuration",
    "stop_sound",
    "store_cookie",
    "system_chat",
    "playerlist_header",
    "nbt_query_response",
    "collect",
    "entity_teleport",
    "test_instance_block_status",
    "set_ticking_state",
    "step_tick",
    "transfer",
    "advancements",
    "entity_update_attributes",
    "entity_effect",
    "declare_recipes",
    "tags",
    "set_projectile_power",
    "custom_report_details",
    "server_links",
    "tracked_waypoint",
    "clear_dialog",
    "show_dialog"
};

inline constexpr array<string_view, 0x42> SERVERBOUND_PLAY_PACKET_NAMES{
    "teleport_confirm",
    "query_block_nbt",
    "select_bundle_item",
    "set_difficulty",
    "change_gamemode",
    "message_acknowledgement",
    "chat_command",
    "chat_command_signed",
    "chat_message",
    "chat_session_update",
    "chunk_batch_received",
    "client_command",
    "tick_end",
    "settings",
    "tab_complete",
    "configuration_acknowledged",
    "enchant_item",
    "window_click",
    "close_window",
    "set_slot_state",
    "cookie_response",
    "custom_payload",
    "debug_sample_subscription",
    "edit_book",
    "query_entity_nbt",
    "use_entity",
    "generate_structure",
    "keep_alive",
    "lock_difficulty",
    "position",
    "position_look",
    "look",
    "flying",
    "vehicle_move",
    "steer_boat",
    "pick_item_from_block",
    "pick_item_from_entity",
    "ping_request",
    "craft_recipe_request",
    "abilities",
    "block_dig",
    "entity_action",
    "player_input",
    "player_loaded",
    "pong",
    "recipe_book",
    "displayed_recipe",
    "name_item",
    "resource_pack_receive",
    "advancement_tab",
    "select_trade",
    "set_beacon_effect",
    "held_item_slot",
    "update_command_block",
    "update_command_block_minecart",
    "set_creative_slot",
    "update_jigsaw_block",
    "update_structure_block",
    "set_test_block",
    "update_sign",
    "arm_animation",
    "spectate",
    "test_instance_block_action",
    "block_place",
    "use_item",
    "custom_click_action"
};


consteval int32_t find_play_packet_identifier(span<const string_view> names, string_view name) {
    for (size_t index = 0; index < names.size(); ++index) {
        if (names[index] == name) {
            return static_cast<int32_t>(index);
        }
    }
    throw "Required Play packet is missing from the version definition";
}

inline constexpr int32_t CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "difficulty");
inline constexpr int32_t SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "held_item_slot");
inline constexpr int32_t CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "keep_alive");
inline constexpr int32_t CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "custom_payload");
inline constexpr int32_t CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "declare_commands");
inline constexpr int32_t CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "tab_complete");
inline constexpr int32_t SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "tab_complete");
inline constexpr int32_t CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "system_chat");
inline constexpr int32_t CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER = find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "open_window");
inline constexpr int32_t SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER = find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "keep_alive");

constexpr bool supports_play_context(const PacketContext& context) {
    return context.protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 && context.state == ProtocolState::Play &&
        (context.direction == PacketDirection::ClientToServer || context.direction == PacketDirection::ServerToClient);
}

}
