// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExecutionPermission.hpp"
#include "control/InventoryMenu.hpp"
#include "control/WorldVisual.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::string_view minecraft_operations[]{
    "open_menu", "update_menu", "close_menu",
    "sidebar", "remove_sidebar", "boss_bar", "remove_boss_bar",
    "action_bar", "clear_action_bar", "title", "clear_title",
    "virtual_entity", "hologram", "waypoint", "marker", "path", "trajectory", "region", "ghost", "remove_visual", "clear_visuals",
    "play_sound", "stop_sound", "particles", "set_weather", "set_time", "restore_weather", "restore_time"
};

struct InterfaceRequest {
    std::uint64_t owner;
    std::string operation;
    nlohmann::json options;
    ExecutionPermission permission;
    std::size_t available = 64;
    bool let_messages_expire = false;
    std::optional<EffectPosition> player = {};
    MenuListener menu_click = {};
};

struct InterfaceReceipt {
    std::vector<std::uint64_t> sequences;
    std::string notice;
    std::weak_ptr<const std::string> opened_menu = {};
};

struct InterfaceUpdate {
    std::vector<MinecraftPacket> packets;
    std::string notice;
    std::weak_ptr<const std::string> opened_menu = {};
};

std::expected<void, std::string> validate_minecraft_options(std::string_view operation, const nlohmann::json& options);

class MinecraftInterface {
public:
    InventoryMenu menu;
    using Clock = std::chrono::steady_clock;

    std::expected<InterfaceUpdate, std::string> apply(std::int32_t protocol, const InterfaceRequest& request, Clock::time_point now);
    std::vector<MinecraftPacket> observe(std::int32_t protocol, std::string_view name, std::span<const std::byte> payload, Clock::time_point now);
    bool local_interaction(std::string_view name, std::span<const std::byte> payload) const;
    void observe_clocks(std::span<const std::byte> payload);
    std::optional<MinecraftPacket> atmosphere(std::int32_t protocol, std::string_view name, std::span<const std::byte> payload);
    std::vector<MinecraftPacket> reset(std::int32_t protocol);

private:
    struct Element {
        std::uint64_t owner = 0;
        std::string id;
        nlohmann::json content;
        Clock::time_point expires{};
    };

    struct Part {
        std::int32_t id;
        WorldDisplay display;
    };

    using VisualKey = std::pair<std::uint64_t, std::string>;
    std::map<VisualKey, std::vector<Part>> visuals;
    std::int32_t next_visual = -2;
    std::string uuid_prefix;
    std::set<std::int32_t> server_entities;
    std::set<std::int32_t> server_uuids;
    Clock::time_point visual_window{};
    std::size_t visual_packets = 0;

    std::string visual(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now);
    void remove_visuals(InterfacePackets& output, std::uint64_t owner, std::string_view id = {});
    void observe_visuals(InterfacePackets& output, std::string_view name, std::span<const std::byte> payload);
    std::string visual_uuid(std::int32_t id) const;

    struct Weather {
        bool raining = false;
        float rain = 0;
        float thunder = 0;
    };

    struct Time {
        std::vector<std::byte> payload;
        std::size_t start = 0;
        std::size_t end = 0;
    };

    std::string effect(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now);
    void restore(InterfacePackets& output, std::uint64_t owner, std::string_view operation);
    std::optional<Time> read_time(int protocol, std::span<const std::byte> payload) const;
    std::vector<std::byte> local_time(int protocol) const;

    std::optional<Weather> weather;
    std::optional<int> overworld_clock;
    std::optional<Time> time;
    Element local_weather;
    Element local_clock;
    std::map<std::pair<std::string, int>, std::uint64_t> sounds;
    Clock::time_point window{};
    int effects = 0;
    int particles = 0;

    Element sidebar;
    std::map<std::pair<std::uint64_t, std::string>, Element> bars;
    Element action;
    Element title;
    InterfacePackets::Timing timing{10, 70, 20};
    std::set<std::string> objectives;
    std::set<std::string> boss_ids;
    std::string server_sidebar;
    bool identifiers_full = false;
};

}
