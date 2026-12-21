// SPDX-License-Identifier: MPL-2.0

#include "control/MinecraftInterface.hpp"

#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::span;
using std::string;
using std::string_view;

namespace {

constexpr int state_ids = InterfacePackets::inventory_state;
constexpr int wide_ids = InterfacePackets::wide_windows;
constexpr int maximum_inventory_bytes = 65536;

int first_window(int protocol) {
    return protocol >= wide_ids ? 1000000 : 101;
}

int window_id(int protocol, span<const byte> payload) {
    if (protocol >= wide_ids) {
        return PacketReader(payload).read_varint().value_or(-1);
    }
    return payload.empty() ? -1 : std::to_integer<int>(payload.front());
}

StructuredPacket decode(int protocol, PacketDirection direction, string_view name, span<const byte> payload) {
    const PacketContext context{protocol, ProtocolState::Play, direction};
    const auto names = get_play_packet_names(context);
    const auto id = std::ranges::find(names, name);
    if (id == names.end() || payload.size() > maximum_inventory_bytes) {
        return {};
    }
    const MinecraftPacket packet{static_cast<int>(id - names.begin()), {payload.begin(), payload.end()}};
    return decode_packet_structure(packet, context, {8192, 32, 512, maximum_inventory_bytes});
}

int field(const StructuredPacket& packet, string_view name, int fallback = -1) {
    const auto* value = find_field_in_anonymous_groups(packet.fields, name);
    return value && value->integer ? static_cast<int>(*value->integer) : fallback;
}

auto entry_at(auto& entries, int page, int slot) {
    return std::ranges::find_if(entries, [&](const auto& entry) {
        return entry.value("page", 1) == page && entry.at("slot") == slot;
    });
}

void patch(json& settings, const json& changes) {
    if (changes.contains("page")) {
        settings["page"] = changes.at("page");
    }
    if (!changes.contains("items")) {
        return;
    }
    auto& entries = settings.at("items");
    for (const auto& change : changes.at("items")) {
        const auto found = entry_at(entries, change.value("page", 1), change.at("slot"));
        if (change.at("item") == "air") {
            if (found != entries.end()) {
                entries.erase(found);
            }
        } else if (found == entries.end()) {
            entries.push_back(change);
        } else {
            *found = change;
        }
    }
}

}

string InventoryMenu::apply(InterfacePackets& output, int protocol, const InterfaceRequest& request, Clock::time_point now) {
    const bool owned = view && view->owner == request.owner;
    if (request.operation.empty()) {
        if (owned) {
            dismiss(output, true);
        }
        return {};
    }
    const bool open = request.operation == "open_menu";
    if (!open && (!owned || view->settings.at("id") != request.options.at("id"))) {
        return "This menu is no longer open for this program.";
    }
    if (request.operation == "close_menu") {
        dismiss(output, true);
        return {};
    }
    if (server_window) {
        return "Close the server container before opening a local menu.";
    }
    if (view && !owned) {
        return "Another program is using the inventory menu.";
    }
    if (!player || !cursor_clear) {
        return "Wait for a complete player inventory and an empty cursor before opening a menu.";
    }
    if (now - rate_window >= std::chrono::seconds(1)) {
        rate_window = now;
        changes = 0;
    }
    if (changes >= 20) {
        return "The local menu reached 20 updates per second.";
    }

    auto settings = open ? request.options : view->settings;
    if (!open) {
        patch(settings, request.options);
        if (settings == view->settings) {
            return {};
        }
        if (const auto valid = validate_minecraft_options("open_menu", settings); !valid) {
            throw std::invalid_argument(valid.error());
        }
    }

    if (!items) {
        items = std::make_shared<const std::map<string_view, int>>(item_identifiers(protocol));
    }
    const int page = settings.value("page", 1);
    const int rows = settings.at("rows");
    std::vector<Stack> stacks(rows * 9, output.menu_item(0, {}));
    for (const auto& entry : settings.at("items")) {
        const auto name = entry.at("item").get<string>();
        if (name == "air") {
            continue;
        }
        const auto id = items->find(name);
        if (id == items->end()) {
            throw std::invalid_argument("This Minecraft release has no item named " + name + ".");
        }
        if (entry.value("page", 1) == page) {
            stacks.at(entry.at("slot").get<std::size_t>()) = output.menu_item(id->second, entry);
        }
    }

    const bool replace = open || protocol < state_ids;
    const auto window = replace ? first_window(protocol) + windows : view->window;
    if (replace && window > (protocol >= wide_ids ? 2000000 : protocol >= state_ids ? 253 : 127)) {
        throw std::invalid_argument("No unused local window IDs remain. Reconnect before opening another menu.");
    }
    if (replace) {
        if (view) {
            output.close_menu(view->window);
        }
        output.open_menu(window, rows, settings.at("title"));
        ++windows;
        last_action = -1;
    }
    auto lifetime = open ? std::make_shared<const string>(settings.at("id").get<string>()) : view->opening;
    auto listener = open ? request.menu_click : view->listener;
    ++changes;
    view = std::make_shared<View>(request.owner, window, std::move(lifetime), std::make_shared<const int>(++revision), std::move(settings), std::move(stacks), std::move(listener));
    refresh(output);
    return {};
}

std::weak_ptr<const string> InventoryMenu::opening() const {
    return view ? view->opening : nullptr;
}

void InventoryMenu::refresh(InterfacePackets& output) const {
    auto stacks = view->stacks;
    stacks.insert(stacks.end(), player->stacks.begin() + 9, player->stacks.begin() + 45);
    output.inventory(view->window, *view->revision, stacks, player->cursor);
}

void InventoryMenu::dismiss(InterfacePackets& output, bool close) {
    if (!view) {
        return;
    }
    if (close) {
        output.close_menu(view->window);
    }
    output.inventory(0, player->state, player->stacks, player->cursor);
    view.reset();
}

void InventoryMenu::reset(InterfacePackets& output) {
    dismiss(output, true);
    server_window = 0;
    player.reset();
    cursor_clear = true;
}

bool InventoryMenu::observe_inventory(int protocol, string_view name, span<const byte> payload) {
    const auto packet = decode(protocol, PacketDirection::ServerToClient, name, payload);
    if (packet.status != StructuredDecodeStatus::Complete || packet.consumed != payload.size()) {
        return false;
    }
    const auto stack = [&](const PacketField& value) {
        const auto data = payload.subspan(value.offset, value.length);
        return Stack(data.begin(), data.end());
    };
    const Stack empty = protocol >= 404 ? Stack{byte{0}} : Stack{byte{255}, byte{255}};
    const auto window = field(packet, "windowId");
    const bool cursor = name == "set_cursor_item" || (name == "set_slot" && (window == -1 || window == 255));
    const auto* item = find_field_in_anonymous_groups(packet.fields, name == "set_slot" ? "item" : "contents");
    if (cursor) {
        cursor_clear = item && stack(*item) == empty;
        if (cursor_clear && player && player->cursor != empty) {
            auto next = std::make_shared<Inventory>(*player);
            next->cursor = empty;
            player = std::move(next);
        }
        return item != nullptr;
    }

    std::shared_ptr<Inventory> next;
    if (name == "window_items") {
        const auto* list = find_field_in_anonymous_groups(packet.fields, "items");
        if (!list || window != 0) {
            return false;
        }
        next = std::make_shared<Inventory>();
        next->cursor = empty;
        if (protocol >= state_ids) {
            const auto* carried = find_field_in_anonymous_groups(packet.fields, "carriedItem");
            if (!carried) {
                return false;
            }
            next->cursor = stack(*carried);
            cursor_clear = next->cursor == empty;
        }
        for (const auto& slot : list->children) {
            if (slot.name.starts_with("[")) {
                next->stacks.push_back(stack(slot));
            }
        }
        if (next->stacks.size() != (protocol >= 107 ? 46 : 45)) {
            return false;
        }
        next->state = field(packet, "stateId", 0);
    } else {
        if (!player || !item) {
            return false;
        }
        next = std::make_shared<Inventory>(*player);
        int index = field(packet, name == "set_slot" ? "slot" : "slotId");
        if (name == "set_player_inventory" || window == -2 || window == 254) {
            if (index < 0 || index > 40) {
                return false;
            }
            index = index < 9 ? index + 36 : index < 36 ? index : index == 40 ? 45 : 44 - index;
        } else if (!window) {
            next->state = field(packet, "stateId", 0);
        } else {
            return false;
        }
        if (index < 0 || index >= static_cast<int>(next->stacks.size())) {
            return false;
        }
        next->stacks[index] = stack(*item);
        std::size_t bytes = 0;
        for (const auto& slot : next->stacks) {
            bytes += slot.size();
        }
        if (bytes > maximum_inventory_bytes) {
            return false;
        }
    }
    player = std::move(next);
    return true;
}

void InventoryMenu::observe(InterfacePackets& output, int protocol, string_view name, span<const byte> payload) {
    if (name == "login" || name == "respawn") {
        reset(output);
    } else if (name == "open_window" || name == "open_horse_window") {
        dismiss(output, true);
        server_window = name == "open_window" && protocol >= 477 ? PacketReader(payload).read_varint().value_or(-1) : window_id(protocol, payload);
    } else if (name == "close_window") {
        dismiss(output, true);
        server_window = 0;
    } else if (name == "set_slot" || name == "window_items" || name == "set_cursor_item" || name == "set_player_inventory") {
        if (!observe_inventory(protocol, name, payload)) {
            dismiss(output, true);
            player.reset();
        } else if (!cursor_clear) {
            dismiss(output, true);
        }
    }
}

bool InventoryMenu::local(int protocol, string_view name, span<const byte> payload) const {
    if (!windows) {
        return false;
    }
    if (name == "select_bundle_item" || name == "set_creative_slot" || name == "select_trade" || name == "name_item" || name == "set_beacon_effect") {
        return bool(view);
    }
    if (name == "set_slot_state") {
        PacketReader reader(payload);
        if (!reader.read_varint()) {
            return true;
        }
        payload = reader.remaining();
    } else if (name != "window_click" && name != "close_window" && name != "enchant_item" &&
        name != "craft_recipe_request" && name != "prepare_crafting_grid" && name != "transaction") {
        return false;
    }
    const int id = window_id(protocol, payload);
    return view || id < 0 || (id >= first_window(protocol) && id < first_window(protocol) + windows);
}

std::optional<MinecraftPacket> InventoryMenu::translate_window(int protocol, bool to_server, int identifier, string_view name, span<const byte> payload) {
    const bool opening = name == "open_window" || name == "open_horse_window";
    if (!opening && !server_window) {
        return {};
    }
    if (!opening && name != "window_items" && name != "set_slot" && name != "close_window" &&
        name != "trade_list" && name != "craft_progress_bar" && name != "craft_recipe_response" &&
        name != "transaction" && name != "window_click" && name != "enchant_item" &&
        name != "set_slot_state" && name != "prepare_crafting_grid" && name != "craft_recipe_request") {
        return {};
    }
    PacketReader reader(payload);
    if (name == "set_slot_state" && !reader.read_varint()) {
        return {};
    }
    const auto offset = payload.size() - reader.remaining().size();
    const bool variable = protocol >= wide_ids || (name == "open_window" && protocol >= 477) ||
        (name == "trade_list" && protocol < 766) || name == "set_slot_state";
    const int id = variable ? reader.read_varint().value_or(-1) : window_id(protocol, reader.remaining());
    const int real = opening ? id : server_window;
    const auto first = first_window(protocol);
    const bool collision = real >= first && real < first + windows;
    const int alias = collision ? first - 1 : real;
    if (to_server && name == "close_window" && id == alias) {
        server_window = 0;
    }
    if (!collision || id != (to_server ? alias : real)) {
        return {};
    }
    const int target = to_server ? real : alias;
    MinecraftPacket result{identifier, {}};
    if (variable) {
        const auto bytes = encode_varint(target);
        result.payload.insert(result.payload.end(), payload.begin(), payload.begin() + offset);
        result.payload.insert(result.payload.end(), bytes.begin(), bytes.end());
        const auto suffix = reader.remaining();
        result.payload.insert(result.payload.end(), suffix.begin(), suffix.end());
    } else {
        result.payload.assign(payload.begin(), payload.end());
        result.payload.at(offset) = byte(target);
    }
    return result;
}

bool InventoryMenu::receive(InterfacePackets& output, int protocol, string_view name, span<const byte> payload) {
    if (!local(protocol, name, payload)) {
        if (name == "window_click" || name == "set_creative_slot" || name == "craft_recipe_request") {
            player.reset();
        }
        return false;
    }
    if (!view) {
        return true;
    }
    if (name == "close_window") {
        if (window_id(protocol, payload) == view->window) {
            dismiss(output, false);
        }
        return true;
    }
    if (name != "window_click" && name != "select_bundle_item" && name != "set_creative_slot") {
        return true;
    }
    const auto now = Clock::now();
    if (now - click_window >= std::chrono::seconds(1)) {
        click_window = now;
        clicks = 0;
    }
    if (++clicks > 32) {
        dismiss(output, true);
        return true;
    }
    refresh(output);
    if (protocol >= 107) {
        output.offhand(player->stacks.at(45));
    }
    if (name != "window_click" || window_id(protocol, payload) != view->window) {
        return true;
    }
    const auto packet = decode(protocol, PacketDirection::ClientToServer, name, payload);
    const auto slot = field(packet, "slot");
    const auto button = field(packet, "mouseButton");
    if (packet.status != StructuredDecodeStatus::Complete || packet.consumed != payload.size() ||
        (protocol >= state_ids && field(packet, "stateId") != *view->revision) ||
        slot < 0 || slot >= static_cast<int>(view->stacks.size()) || field(packet, "mode") != 0 ||
        (button != 0 && button != 1) || !view->listener) {
        return true;
    }
    if (protocol < 755) {
        const auto action = field(packet, "action") & 65535;
        if (action <= last_action) {
            return true;
        }
        last_action = action;
    }
    const auto& settings = view->settings;
    const auto& entries = settings.at("items");
    const int page = settings.value("page", 1);
    const auto found = entry_at(entries, page, slot);
    if (found != entries.end() && found->contains("action") && found->at("item") != "air") {
        json event{
            {"event", "menu_click"},
            {"menu", settings.at("id")},
            {"action", found->at("action")},
            {"value", found->value("value", "")},
            {"item", found->at("item")},
            {"page", page},
            {"slot", slot},
            {"button", button == 0 ? "left" : "right"},
            {"revision", *view->revision}
        };
        view->listener({std::move(event), view->revision});
    }
    return true;
}

}
