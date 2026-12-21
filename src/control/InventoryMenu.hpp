// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/InterfacePackets.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>

namespace m1tmc {

struct InterfaceRequest;

struct MenuClick {
    nlohmann::json value;
    std::weak_ptr<const int> revision;
};

using MenuListener = std::function<void(MenuClick)>;

inline bool menu_key(std::string_view key) {
    return !key.empty() && key.size() <= 64 &&
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string_view::npos;
}

inline bool menu_operation(std::string_view operation) {
    return operation == "open_menu" || operation == "update_menu" || operation == "close_menu";
}

class InventoryMenu {
public:
    using Clock = std::chrono::steady_clock;

    std::string apply(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now);
    void observe(InterfacePackets& output, int protocol, std::string_view name, std::span<const std::byte> payload);
    bool local(int protocol, std::string_view name, std::span<const std::byte> payload) const;
    bool receive(InterfacePackets& output, int protocol, std::string_view name, std::span<const std::byte> payload);
    std::optional<MinecraftPacket> translate_window(int protocol, bool to_server, int identifier, std::string_view name, std::span<const std::byte> payload);
    void reset(InterfacePackets& output);
    std::weak_ptr<const std::string> opening() const;

private:
    using Stack = InterfacePackets::Stack;
    struct Inventory {
        std::vector<Stack> stacks;
        Stack cursor;
        int state = 0;
    };

    struct View {
        std::uint64_t owner;
        int window;
        std::shared_ptr<const std::string> opening;
        std::shared_ptr<const int> revision;
        nlohmann::json settings;
        std::vector<Stack> stacks;
        MenuListener listener;
    };

    void dismiss(InterfacePackets& output, bool close);
    void refresh(InterfacePackets& output) const;
    bool observe_inventory(int protocol, std::string_view name, std::span<const std::byte> payload);

    std::shared_ptr<const Inventory> player;
    std::shared_ptr<const View> view;
    std::shared_ptr<const std::map<std::string_view, int>> items;
    int server_window = 0;
    int windows = 0;
    int revision = 0;
    Clock::time_point rate_window{};
    int changes = 0;
    Clock::time_point click_window{};
    int clicks = 0;
    int last_action = -1;
    bool cursor_clear = true;
};

}
