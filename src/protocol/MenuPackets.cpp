// SPDX-License-Identifier: MPL-2.0

#include "protocol/InterfacePackets.hpp"

#include "codec/Binary.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/VarInt.hpp"
#include "protocol/NbtDocument.hpp"

#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;

void InterfacePackets::open_menu(int window, int rows, const json& title) {
    packet("open_window");
    auto& bytes = packets.back().payload;
    if (protocol >= 477) {
        integer(window);
        integer(rows - 1);
        component(title);
    } else {
        bytes.push_back(byte(window));
        if (protocol < titles) {
            bytes.push_back(byte{0});
            string(legacy(title));
            bytes.push_back(byte(rows * 9));
            bytes.push_back(byte{1});
        } else {
            string("minecraft:chest");
            component(title);
            bytes.push_back(byte(rows * 9));
        }
    }
}

void InterfacePackets::close_menu(int window) {
    packet("close_window");
    if (protocol >= wide_windows) {
        integer(window);
    } else {
        packets.back().payload.push_back(byte(window));
    }
}

void InterfacePackets::inventory(int window, int state, std::span<const Stack> stacks, const Stack& cursor) {
    packet("window_items");
    auto& bytes = packets.back().payload;
    if (protocol >= wide_windows) {
        integer(window);
    } else {
        bytes.push_back(byte(window));
    }
    if (protocol >= inventory_state) {
        integer(state);
        integer(static_cast<int>(stacks.size()));
    } else {
        append_fixed_bytes(bytes, stacks.size(), 2);
    }
    for (const auto& slot : stacks) {
        bytes.insert(bytes.end(), slot.begin(), slot.end());
    }
    if (protocol >= inventory_state) {
        bytes.insert(bytes.end(), cursor.begin(), cursor.end());
    } else {
        packet("set_slot");
        auto& carried = packets.back().payload;
        append_fixed_bytes(carried, 0xffffff, 3);
        carried.insert(carried.end(), cursor.begin(), cursor.end());
    }
}

void InterfacePackets::offhand(const Stack& stack) {
    if (protocol >= wide_windows) {
        packet("set_player_inventory");
        integer(40);
    } else {
        packet("set_slot");
        packets.back().payload.push_back(byte{254});
        if (protocol >= inventory_state) {
            integer(0);
        }
        append_fixed_bytes(packets.back().payload, 40, 2);
    }
    auto& bytes = packets.back().payload;
    bytes.insert(bytes.end(), stack.begin(), stack.end());
}

InterfacePackets::Stack InterfacePackets::menu_item(int id, const json& entry) {
    if (id <= 0) {
        return protocol >= 404 ? Stack{byte{0}} : Stack{byte{255}, byte{255}};
    }
    const auto label = [](const json& value) {
        json result = value.is_object() ? value : json::object();
        result["text"] = plain(value);
        if (!result.contains("italic")) {
            result["italic"] = false;
        }
        return result;
    };
    const auto count = entry.value("count", 1);
    const auto lines = entry.value("description", json::array());
    if (protocol >= 766) {
        packets.emplace_back();
        integer(count);
        integer(id);
        integer(int(entry.contains("name")) + int(!lines.empty()));
        integer(0);
        if (entry.contains("name")) {
            integer(protocol >= 774 ? 6 : 5);
            component(label(entry.at("name")));
        }
        if (!lines.empty()) {
            integer(protocol >= 774 ? 11 : protocol >= wide_windows ? 8 : 7);
            integer(static_cast<int>(lines.size()));
            for (const auto& line : lines) {
                component(label(line));
            }
        }
        auto bytes = std::move(packets.back().payload);
        packets.pop_back();
        return bytes;
    }

    Stack bytes;
    if (protocol >= 404) {
        bytes.push_back(byte{1});
        const auto encoded = encode_varint(id);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    } else {
        append_fixed_bytes(bytes, id, 2);
    }
    bytes.push_back(byte(count));
    if (protocol < 393) {
        append_fixed_bytes(bytes, 0, 2);
    }
    auto display = json::array();
    if (entry.contains("name")) {
        const auto name = label(entry.at("name"));
        display.push_back({{"name", "Name"}, {"type", "string"}, {"value", protocol >= 393 ? name.dump() : legacy(name)}});
    }
    if (!lines.empty()) {
        auto lore = json::array();
        for (const auto& line : lines) {
            const auto text = label(line);
            lore.push_back({{"type", "string"}, {"value", protocol >= 477 ? text.dump() : legacy(text)}});
        }
        display.push_back({{"name", "Lore"}, {"type", "list"}, {"element", "string"}, {"value", std::move(lore)}});
    }
    const json field{{"name", "display"}, {"type", "compound"}, {"value", std::move(display)}};
    json tag{{"type", "compound"}, {"value", json::array({field})}};
    if (protocol < 764) {
        tag["name"] = "";
    }
    auto data = detail::encode_nbt_tag(tag, protocol < 764);
    if (protocol < titles) {
        auto compressed = compress_gzip_payload(data);
        if (!compressed || compressed->size() > 32767) {
            throw std::invalid_argument("Could not encode the menu item.");
        }
        append_fixed_bytes(bytes, compressed->size(), 2);
        data = std::move(*compressed);
    }
    bytes.insert(bytes.end(), data.begin(), data.end());
    return bytes;
}

}
