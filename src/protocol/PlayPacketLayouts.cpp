// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketDecoderLayout.hpp"
#include "protocol/WorldPacketReader.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <span>

namespace m1tmc::packet_decoder_layout {

namespace {

using std::string_view;

constexpr string_view simple_particles[]{
    "angry_villager",
    "ash",
    "bubble",
    "bubble_column_up",
    "bubble_pop",
    "campfire_cosy_smoke",
    "campfire_signal_smoke",
    "cherry_leaves",
    "cloud",
    "composter",
    "copper_fire_flame",
    "crimson_spore",
    "crit",
    "current_down",
    "damage_indicator",
    "dolphin",
    "dragon_breath",
    "dripping_dripstone_lava",
    "dripping_dripstone_water",
    "dripping_honey",
    "dripping_lava",
    "dripping_obsidian_tear",
    "dripping_water",
    "dust_plume",
    "effect",
    "egg_crack",
    "elder_guardian",
    "electric_spark",
    "enchant",
    "enchanted_hit",
    "end_rod",
    "explosion",
    "explosion_emitter",
    "falling_dripstone_lava",
    "falling_dripstone_water",
    "falling_honey",
    "falling_lava",
    "falling_nectar",
    "falling_obsidian_tear",
    "falling_spore_blossom",
    "falling_water",
    "firefly",
    "firework",
    "fishing",
    "flame",
    "flash",
    "glow",
    "glow_squid_ink",
    "gust",
    "gust_emitter_large",
    "gust_emitter_small",
    "happy_villager",
    "heart",
    "infested",
    "instant_effect",
    "item_cobweb",
    "item_slime",
    "item_snowball",
    "landing_honey",
    "landing_lava",
    "landing_obsidian_tear",
    "large_smoke",
    "lava",
    "mycelium",
    "nautilus",
    "note",
    "noxious_gas",
    "noxious_gas_cloud",
    "ominous_spawning",
    "orange_poplar_leaves",
    "pale_oak_leaves",
    "pause_mob_growth",
    "poof",
    "portal",
    "raid_omen",
    "rain",
    "red_poplar_leaves",
    "reset_mob_growth",
    "reverse_portal",
    "scrape",
    "sculk_charge_pop",
    "sculk_soul",
    "small_flame",
    "small_gust",
    "smoke",
    "sneeze",
    "snowflake",
    "sonic_boom",
    "soul",
    "soul_fire_flame",
    "spit",
    "splash",
    "spore_blossom_air",
    "squid_ink",
    "sulfur_bubbles",
    "sulfur_cube_goo",
    "sweep_attack",
    "totem_of_undying",
    "trial_omen",
    "trial_spawner_detected_player",
    "trial_spawner_detected_player_ominous",
    "trial_spawner_detection",
    "trial_spawner_detection_ominous",
    "underwater",
    "vault_connection",
    "warped_spore",
    "wax_off",
    "wax_on",
    "white_ash",
    "white_smoke",
    "witch",
    "yellow_poplar_leaves"
};

constexpr string_view unit_parsers[]{
    "minecraft:nbt_tag",
    "minecraft:style",
    "minecraft:item_slots",
    "minecraft:loot_table",
    "minecraft:loot_modifier",
    "minecraft:loot_predicate"
};

void add_empty_cases(json& layout, const std::string& selector, std::span<const string_view> names) {
    if (layout.is_array() && layout.size() == 2 && layout[0] == "container") {
        const json* mappings = nullptr;

        for (auto& field : layout[1]) {
            auto& type = field.at("type");
            if (!type.is_array()) {
                continue;
            }

            if (type[0] == "mapper" && field.contains("name") && field.at("name") == selector) {
                mappings = &type[1].at("mappings");
            } else if (mappings && type[0] == "switch" && type[1].at("compareTo") == selector) {
                auto& cases = type[1].at("fields");
                for (const auto& mapping : *mappings) {
                    const auto& name = mapping.get_ref<const std::string&>();
                    if (!cases.contains(name) && std::ranges::find(names, name) != names.end()) {
                        cases[name] = "void";
                    }
                }
            }
        }
    }

    if (layout.is_structured()) {
        for (auto& child : layout) {
            add_empty_cases(child, selector, names);
        }
    }
}

void complete_block_changes(json& fields) {
    auto& records = fields.back().at("type").at(1);
    if (fields.front().at("name") == "chunkCoordinates") {
        auto& coordinates = fields.front().at("type").at(1);
        for (auto& axis : coordinates) {
            if (axis.at("name") == "y" && axis.at("size") == 20) {
                axis["signed"] = true;
            }
        }
        if (records.at("type") == "varint") {
            records["type"] = "varlong";
        }
    }

    if (records.contains("count") && records.at("count") == "recordCount") {
        for (auto& field : fields) {
            if (field.at("name") == "recordCount" || field.at("name") == "dataLength") {
                field["type"] = json::array({"count", {{"type", field.at("type")}, {"countFor", "records"}}});
            }
        }
        records["byteLength"] = "dataLength";
    }
}

void complete_lighting(json& packet) {
    auto& fields = packet.at(1);
    const json section = json::array({"buffer", {{"countType", "varint"}, {"size", world_packet::light_section_bytes}}});

    if (fields.back().at("type") == "restBuffer" && fields.back().at("name") == "data") {
        fields.erase(fields.end() - 1);
        for (const std::string name : {"skyLight", "blockLight"}) {
            const auto empty = name == "skyLight" ? "emptySkyLightMask" : "emptyBlockLightMask";
            const json array = json::array({"array", {{"count", name + "Mask"}, {"emptyMask", empty}, {"type", section}}});
            fields.push_back({{"name", name}, {"type", array}});
        }
        return;
    }

    const json bytes = json::array({"array", {{"countType", "varint"}, {"type", "u8"}}});
    for (auto& field : fields) {
        if (field.contains("name") && (field.at("name") == "skyLight" || field.at("name") == "blockLight")) {
            auto& type = field.at("type");
            if (type.is_array() && type[0] == "array" && type[1].at("type") == bytes) {
                type[1]["type"] = section;
            }
        }
    }
}

}

void complete_play_layout(json& schema) {
    auto& types = schema.at("types");
    auto& packets = schema.at("directions").at("toClient");

    if (types.contains("Particle")) {
        add_empty_cases(types.at("Particle"), "type", simple_particles);
    }
    if (types.contains("command_node")) {
        add_empty_cases(types.at("command_node"), "parser", unit_parsers);
    }
    if (types.contains("SlotComponent")) {
        constexpr string_view displays[]{"default", "hidden"};
        add_empty_cases(types.at("SlotComponent"), "type", displays);
    }
    if (packets.contains("packet_tracked_waypoint")) {
        constexpr string_view waypoints[]{"empty"};
        add_empty_cases(packets.at("packet_tracked_waypoint"), "type", waypoints);
    }

    if (packets.contains("packet_multi_block_change")) {
        complete_block_changes(packets.at("packet_multi_block_change").at(1));
    }
    if (packets.contains("packet_update_light")) {
        complete_lighting(packets.at("packet_update_light"));
        complete_lighting(packets.at("packet_map_chunk"));
    }
    if (packets.contains("packet_map_chunk_bulk")) {
        auto& data = packets.at("packet_map_chunk_bulk").at(1).back();
        if (data.at("type") == "restBuffer") {
            data["type"] = "bulkChunkData";
        }
    }
}

}
