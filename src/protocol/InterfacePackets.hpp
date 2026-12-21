// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

inline constexpr std::string_view minecraft_colors[]{
    "black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
    "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"
};

inline constexpr std::string_view boss_colors[]{"pink", "blue", "red", "green", "yellow", "purple", "white"};
inline constexpr std::string_view boss_styles[]{"solid", "notched_6", "notched_10", "notched_12", "notched_20"};

inline constexpr std::string_view sound_categories[]{"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice", "ui"};
inline constexpr std::string_view weather_types[]{"clear", "rain", "thunder"};
using EffectPosition = std::array<double, 3>;

struct ParticleChoice;
struct WorldDisplay {
    EffectPosition position{};
    EffectPosition scale{1, 1, 1};
    std::array<double, 4> rotation{0, 0, 0, 1};
    std::string block;
    nlohmann::json text;
    bool through = false;
    bool glow = false;
    bool smooth = false;

    bool operator==(const WorldDisplay&) const = default;
};

class InterfacePackets {
public:
    static constexpr int titles = 47;
    static constexpr int boss_bars = 107;
    static constexpr int title_overlay = 315;
    static constexpr int inventory_state = 756;
    static constexpr int binary_components = 765;
    static constexpr int wide_windows = 768;

    using Timing = std::array<std::int32_t, 3>;

    explicit InterfacePackets(std::int32_t protocol) : protocol(protocol) {}

    using Stack = std::vector<std::byte>;
    void open_menu(int window, int rows, const nlohmann::json& title);
    void close_menu(int window);
    void inventory(int window, int state, std::span<const Stack> stacks, const Stack& cursor);
    void offhand(const Stack& stack);
    Stack menu_item(int id, const nlohmann::json& entry);

    void spawn_display(std::int32_t id, std::string_view uuid, bool text, const EffectPosition& position);
    void move_display(std::int32_t id, const EffectPosition& position);
    void style_display(std::int32_t id, const WorldDisplay& display, const WorldDisplay* previous = nullptr);
    void destroy_displays(std::span<const std::int32_t> ids);

    void sidebar(std::string_view id, const nlohmann::json& previous, const nlohmann::json& next);
    void boss_bar(std::string_view uuid, const nlohmann::json& previous, const nlohmann::json& next);
    void action_bar(const nlohmann::json& text);
    void title(const nlohmann::json& options);
    void title_time(const Timing& ticks);
    void clear_title();

    void sound(std::string_view resource, int category, const EffectPosition& position, const nlohmann::json& options);
    void stop_sound(std::string_view resource, int category);
    void particles(const ParticleChoice& particle, int id, const EffectPosition& position, const nlohmann::json& options);
    void weather(bool raining, float rain, float thunder);
    void time(std::span<const std::byte> payload);

    std::vector<MinecraftPacket> packets;
    bool shortened = false;

private:
    void packet(std::string_view name);
    void integer(std::int32_t value);
    void string(std::string_view value);
    static std::string plain(const nlohmann::json& value);
    static std::string legacy(const nlohmann::json& value);
    void component(const nlohmann::json& value);
    void objective(std::string_view id, int mode, const nlohmann::json& title);
    std::string legacy_entry(const nlohmann::json& line, std::size_t index);
    void title_packet(std::string_view name, int action);

    std::int32_t protocol;
};

}
