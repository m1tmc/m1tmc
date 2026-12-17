// SPDX-License-Identifier: MPL-2.0

#include "control/InventoryObservation.hpp"

#include "NativeOperations.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/ObservedItem.hpp"

#include <algorithm>
#include <map>

namespace m1tmc {

namespace {

using nlohmann::json;
using std::string;
using std::string_view;

json stack_value(const PacketField& slot, std::int32_t protocol) {
    const auto stack = observed_stack(slot);
    if (!stack) {
        return nullptr;
    }
    if (!stack->quantity) {
        return {{"count", 0}};
    }

    const auto name = get_entity_item_name(protocol, stack->identifier);
    string key = name ? string(*name) : std::to_string(protocol) + "#" + std::to_string(stack->identifier);
    if (const auto* damage = find_field_in_anonymous_groups(slot.children, "itemDamage"); damage && damage->integer && *damage->integer) {
        key += ":" + std::to_string(*damage->integer);
    }
    return {{"item", key}, {"id", stack->identifier}, {"count", stack->quantity}};
}

json offer_value(const PacketField& trade, std::int32_t protocol) {
    json offer = json::object();
    for (const auto& field : trade.children) {
        if (field.name == "inputItem1" || field.name == "inputItem2" || field.name == "outputItem") {
            const auto stack = stack_value(field, protocol);
            if (stack.is_object()) {
                offer[field.name] = stack.value("item", "");
                offer[field.name + "Count"] = stack.at("count");
            } else {
                offer[field.name] = nullptr;
            }
        } else if (field.integer && (field.name == "nbTradeUses" || field.name == "maximumNbTradeUses" ||
            field.name == "tradeDisabled" || field.name == "specialPrice" || field.name == "demand")) {
            offer[field.name] = *field.integer;
        }
    }
    return offer;
}

}

void add_inventory_observation(json& packet, const StructuredPacket& decoded) {
    if (packet.at("state") != "play" || packet.at("direction") != "s2c" || !packet.at("name").is_string()) {
        return;
    }
    const auto& name = packet.at("name").get_ref<const string&>();
    if (name != "window_items" && name != "set_slot" && name != "set_cursor_item" &&
        name != "set_player_inventory" && name != "trade_list") {
        return;
    }

    const auto protocol = packet.at("protocolVersion").get<std::int32_t>();
    json inventory = json::object();
    for (const auto& field : decoded.fields) {
        if (field.name == "windowId" && field.integer) {
            auto window = *field.integer;
            if (name == "set_slot" && field.length == 1 && (window == 254 || window == 255)) {
                window -= 256;
            }
            inventory["windowId"] = window;
        } else if (field.name == "items" || field.name == "trades") {
            auto& entries = inventory[field.name] = json::array();
            for (const auto& child : field.children) {
                if (child.name.starts_with("[")) {
                    entries.push_back(field.name == "items" ? stack_value(child, protocol) : offer_value(child, protocol));
                }
            }
        } else if (field.name == "item" || field.name == "contents" || field.name == "carriedItem") {
            inventory[field.name] = stack_value(field, protocol);
        }
    }
    packet["inventory"] = std::move(inventory);
}

namespace native {

namespace {

int slot_number(const json& field) {
    if (!field.is_number_integer() || field < -2 || field > 65535) {
        throw std::invalid_argument("Invalid inventory index.");
    }
    return field.get<int>();
}

int player_slot(int raw) {
    if (raw >= 0 && raw < 9) {
        return raw + 36;
    }
    if (raw >= 9 && raw < 36) {
        return raw;
    }
    if (raw >= 36 && raw < 40) {
        return 44 - raw;
    }
    return raw == 40 ? 45 : -1;
}

bool same_offer(const json& first, const json& second) {
    for (const auto key : {"inputItem1", "inputItem1Count", "inputItem2", "inputItem2Count", "outputItem", "outputItemCount"}) {
        if (first.contains(key) != second.contains(key)) {
            return false;
        }
        if (first.contains(key) && (first.at(key).is_null() || first.at(key) != second.at(key))) {
            return false;
        }
    }
    return first.contains("inputItem1") && first.contains("outputItem") && first.at("outputItem") != "";
}

void observe_offers(json& state, json& report, const json& offers, ProgramWork& work) {
    if (!offers.is_array() || offers.size() > 128) {
        throw std::invalid_argument("Invalid offer list.");
    }
    auto& outcomes = report["outcomes"] = json::array();
    const auto& previous = state.at("offers");
    for (size_t index = 0; index < std::min(previous.size(), offers.size()); ++index) {
        work.charge(16);
        const auto& before = previous.at(index);
        const auto& after = offers.at(index);
        if (!same_offer(before, after) || !before.contains("nbTradeUses") || !after.contains("nbTradeUses")) {
            continue;
        }
        const auto old_count = count(before.at("nbTradeUses"), 2147483647);
        const auto new_count = count(after.at("nbTradeUses"), 2147483647);
        if (new_count > old_count) {
            outcomes.push_back({{"offer", index}, {"usesAdded", new_count - old_count}, {"selected", state.contains("selected") && state.at("selected") == index}});
        }
    }
    state["offers"] = offers;
    report["offers"] = offers;
}

class SlotChanges {
public:
    SlotChanges(json& state, json& report, ProgramWork& work) :
        slots(state.at("slots")), changes(report.at("changes")), work(work) {}

    void observe(int window, int slot, const json& stack) {
        work.charge(32);
        const auto address = std::to_string(window) + "/" + std::to_string(slot);
        if (!stack.is_object() || !stack.contains("count") || (window >= 0 && slot < 0)) {
            slots.erase(address);
            incomplete = true;
            return;
        }

        const auto quantity = count(stack.at("count"), 2147483647);
        if (quantity && (!stack.at("item").is_string() || text_of(stack.at("item")).size() > 256)) {
            throw std::invalid_argument("Invalid observed item.");
        }

        if (!slots.contains(address)) {
            ++baselines;
        } else {
            const auto& before = slots.at(address);
            const auto prior = count(before.at("count"), 2147483647);
            const bool same = prior && quantity && before.at("item") == stack.at("item");
            if (prior && (!same || quantity != prior)) {
                change(window, slot, before, prior, same ? quantity : 0);
            }
            if (quantity && !same) {
                change(window, slot, stack, 0, quantity);
            }
        }
        slots[address] = stack;
    }

    void finish(json& report) {
        std::multimap<std::pair<string, int>, size_t> removed;
        for (size_t index = 0; index < changes.size(); ++index) {
            const auto& change = changes[index];
            const auto delta = change.at("delta").get<int>();
            if (delta < 0) {
                removed.emplace(std::pair{text_of(change.at("item")), -delta}, index);
            }
        }
        for (auto& change : changes) {
            const auto found = removed.find({text_of(change.at("item")), change.at("delta").get<int>()});
            if (found != removed.end()) {
                const auto& source = changes[found->second];
                change["possibleTransferFrom"] = source.at("slot");
                change["fromWindow"] = source.at("window");
                removed.erase(found);
            }
        }
        report["baselines"] = baselines;
        report["incomplete"] = incomplete;
    }

private:
    void change(int window, int slot, const json& stack, int before, int after) {
        const auto& item = text_of(stack.at("item"));
        if (item.size() > 256) {
            throw std::invalid_argument("Invalid item key.");
        }
        changes.push_back({
            {"window", window}, {"slot", slot}, {"item", item}, {"before", before}, {"after", after},
            {"delta", after - before}, {"kind", !before ? "added" : !after ? "removed" : "quantity"}
        });
    }

    json& slots;
    json& changes;
    ProgramWork& work;
    size_t baselines = 0;
    bool incomplete = false;
};

}

json inventory_update(json& previous, const json& packet, ProgramWork& work) {
    const auto& name = text_of(packet.at("name"));
    const auto& fields = packet.at("fields");
    const auto& sequence = packet.at("sequence");
    const auto scope = json::array({
        packet.at("sessionId"), packet.at("protocolVersion"), packet.value("protocolGeneration", json{}),
        packet.value("observationEpoch", json{})
    });
    const bool reset = previous.empty() || previous.at("scope") != scope ||
        packet.value("droppedEventsBefore", "0") != "0" || name == "respawn" || name == "login" ||
        name == "open_window" || name == "open_horse_window" || name == "close_window";
    const bool complete = packet.at("decodeStatus") == "complete" || packet.contains("inventory");
    json report{
        {"event", name}, {"sequence", sequence}, {"changes", json::array()},
        {"reset", reset || !complete}, {"incomplete", !complete}
    };
    if (reset || !complete) {
        previous = {{"scope", scope}, {"slots", json::object()}, {"offers", json::array()}, {"opened", sequence}};
    }
    if (!complete) {
        report["state"] = std::move(previous);
        return report;
    }

    if (name == "open_window" || name == "open_horse_window") {
        previous["window"] = fields.at("windowId");
        if (fields.contains("inventoryType")) {
            report["type"] = fields.at("inventoryType");
            if (report.at("type") == "minecraft:villager") {
                previous["merchant"] = true;
            }
        }
        report["window"] = fields.at("windowId");
    } else if (name == "select_trade" && fields.contains("slot")) {
        previous["selected"] = fields.at("slot");
        report["selected"] = fields.at("slot");
    } else if (name == "window_click") {
        report["click"] = {{"window", fields.at("windowId")}, {"slot", fields.at("slot")}};
        if (previous.value("merchant", false) && previous.at("window") == fields.at("windowId") && fields.at("slot") == 2) {
            report["attempt"] = report.at("click");
            if (previous.contains("selected")) {
                report["attempt"]["selected"] = previous.at("selected");
            }
        }
    } else if (packet.contains("inventory")) {
        const auto& inventory = packet.at("inventory");
        auto window = inventory.contains("windowId") ? slot_number(inventory.at("windowId")) : 0;
        if (window > 0 && previous.value("window", -1) != window) {
            previous = {{"scope", scope}, {"slots", json::object()}, {"offers", json::array()}, {"opened", sequence}, {"window", window}};
            report["reset"] = true;
        }

        SlotChanges changes(previous, report, work);
        if (name == "trade_list") {
            previous["merchant"] = window > 0;
            observe_offers(previous, report, inventory.at("trades"), work);
        } else if (name == "window_items") {
            const auto& items = inventory.at("items");
            if (!items.is_array() || items.size() > 128) {
                throw std::invalid_argument("Invalid window contents.");
            }
            const auto width = window == 0 ? "playerWidth" : "containerWidth";
            if (previous.contains(width) && previous.at(width) != items.size()) {
                previous["slots"].clear();
                report["reset"] = true;
            }
            previous[width] = items.size();
            int slot = 0;
            for (const auto& stack : items) {
                changes.observe(window, slot++, stack);
            }
            if (inventory.contains("carriedItem")) {
                changes.observe(-1, -1, inventory.at("carriedItem"));
            }
        } else if (name == "set_cursor_item") {
            changes.observe(-1, -1, inventory.at("contents"));
        } else if (name == "set_player_inventory") {
            changes.observe(0, player_slot(slot_number(fields.at("slotId"))), inventory.at("contents"));
        } else if (name == "set_slot") {
            auto slot = slot_number(fields.at("slot"));
            if (window == -1) {
                slot = -1;
            } else if (window == -2) {
                slot = player_slot(slot);
                window = 0;
            }
            changes.observe(window, slot, inventory.at("item"));
        }
        changes.finish(report);
    }
    report["state"] = std::move(previous);
    return report;
}

}
}
