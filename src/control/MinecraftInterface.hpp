#pragma once

#include "control/ExecutionPermission.hpp"
#include "protocol/InterfacePackets.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::string_view minecraft_operations[]{
    "sidebar", "remove_sidebar", "boss_bar", "remove_boss_bar",
    "action_bar", "clear_action_bar", "title", "clear_title"
};

struct InterfaceRequest {
    std::uint64_t owner;
    std::string operation;
    nlohmann::json options;
    ExecutionPermission permission;
    std::size_t available = 64;
    bool let_messages_expire = false;
};

struct InterfaceReceipt {
    std::vector<std::uint64_t> sequences;
    std::string notice;
};

struct InterfaceUpdate {
    std::vector<MinecraftPacket> packets;
    std::string notice;
};

std::expected<void, std::string> validate_minecraft_options(std::string_view operation, const nlohmann::json& options);

class MinecraftInterface {
public:
    using Clock = std::chrono::steady_clock;

    std::expected<InterfaceUpdate, std::string> apply(std::int32_t protocol, const InterfaceRequest& request, Clock::time_point now);
    std::vector<MinecraftPacket> observe(std::int32_t protocol, std::string_view name, std::span<const std::byte> payload, Clock::time_point now);
    std::vector<MinecraftPacket> reset(std::int32_t protocol);

private:
    struct Element {
        std::uint64_t owner = 0;
        std::string id;
        nlohmann::json content;
        Clock::time_point expires{};
    };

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
