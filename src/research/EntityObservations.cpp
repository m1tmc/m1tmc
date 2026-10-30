// SPDX-License-Identifier: MPL-2.0

#include "protocol/EntityType.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/EntityTracker.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::bit_cast;
using std::byte;
using std::int32_t;
using std::isfinite;
using std::move;
using std::numeric_limits;
using std::optional;
using std::ostringstream;
using std::pair;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::uint32_t;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_OBSERVATION_VALUE = 192;
constexpr size_t MAXIMUM_OBSERVATION_SUMMARY = 384;

const PacketField* field(const vector<PacketField>& fields, string_view name) {
    for (const auto& value : fields) {
        if (value.name == name) {
            return &value;
        }
        if (value.name == "anonymous") {
            if (const auto nested = field(value.children, name)) {
                return nested;
            }
        }
    }
    return nullptr;
}

optional<int32_t> integer(const PacketField* value) {
    if (!value || !value->integer || *value->integer < 0 || *value->integer > numeric_limits<int32_t>::max()) {
        return {};
    }
    return static_cast<int32_t>(*value->integer);
}

optional<double> number(const PacketField* value, const vector<byte>& payload, bool wide = false) {
    if (!value || !value->encoding || value->encoding->kind != (wide ? "f64" : "f32") || value->length != (wide ? 8 : 4) || value->offset > payload.size() ||
        payload.size() - value->offset < value->length) {
        return {};
    }
    uint64_t bits = 0;
    for (size_t index = 0; index < value->length; ++index) {
        bits = (bits << 8) | to_integer<unsigned int>(payload[value->offset + index]);
    }
    const double result = value->length == 8 ? bit_cast<double>(bits) : bit_cast<float>(static_cast<uint32_t>(bits));
    return isfinite(result) ? optional<double>{result} : optional<double>{};
}

string decimal(double value) {
    ostringstream output;
    output.precision(9);
    output << value;
    return output.str();
}

void summarize(const PacketField& value, string& output, size_t depth = 0) {
    if (output.size() >= MAXIMUM_OBSERVATION_VALUE || depth > 8) {
        return;
    }
    if (value.children.empty()) {
        if (!output.empty()) {
            output += ", ";
        }
        output += value.name + '=' + value.value;
    } else {
        for (const auto& child : value.children) {
            summarize(child, output, depth + 1);
        }
    }
}

string equipment_slot(int32_t protocol, int32_t slot) {
    static constexpr string_view legacy[]{"main hand", "boots", "leggings", "chestplate", "helmet"};
    static constexpr string_view modern[]{"main hand", "off hand", "boots", "leggings", "chestplate", "helmet", "body", "saddle"};
    if (protocol <= 47 && slot < 5) {
        return string(legacy[slot]);
    }
    if (protocol > 47 && slot < 6) {
        return string(modern[slot]);
    }
    if ((slot == 6 && protocol >= 766) || (slot == 7 && protocol >= 770)) {
        return string(modern[slot]);
    }
    return "slot #" + to_string(slot);
}

optional<string> item_summary(const PacketField* item, int32_t protocol) {
    if (!item) {
        return {};
    }
    const auto present = field(item->children, "present");
    const auto count = field(item->children, "itemCount");
    auto id = field(item->children, "itemId");
    if (!id) {
        id = field(item->children, "blockId");
    }
    if ((present && present->integer == 0) || (id && id->integer == -1) || (count && count->integer == 0)) {
        return "empty (observed)";
    }
    const auto identifier = integer(id);
    const auto amount = integer(count);
    if (!identifier || !amount || *amount == 0) {
        return {};
    }
    const auto name = get_entity_item_name(protocol, *identifier);
    string result = name ? string(*name) + " (#" + to_string(*identifier) + ')' : "item #" + to_string(*identifier);
    result += " x" + to_string(*amount);
    if (const auto damage = field(item->children, "itemDamage"); damage && damage->integer) {
        result += " | damage/data " + to_string(*damage->integer);
    }
    for (const string_view key : {"addedComponentCount", "removedComponentCount"}) {
        if (const auto components = field(item->children, key); components && components->integer) {
            result += " | " + string(key == "addedComponentCount" ? "added components " : "removed components ") + to_string(*components->integer);
        }
    }
    return result;
}

string group_for(string_view packet_name) {
    if (packet_name == "entity_metadata" || packet_name.starts_with("spawn_entity") || packet_name == "named_entity_spawn") {
        return "metadata";
    }
    if (packet_name == "entity_equipment") {
        return "equipment";
    }
    if (packet_name == "entity_effect" || packet_name == "remove_entity_effect") {
        return "effects";
    }
    if (packet_name == "entity_update_attributes") {
        return "attributes";
    }
    if (packet_name == "update_health") {
        return "vitals";
    }
    return {};
}

bool belongs_to(string_view key, string_view group) {
    return group.empty() || (group == "metadata" && (key == "Health" || key.starts_with("Metadata"))) ||
        (group == "attributes" && key == "Scale") || (group == "equipment" && key.starts_with("Equipment:")) || (group == "effects" && key.starts_with("Effect:")) ||
        (group == "vitals" && (key == "Health" || key == "Food" || key == "Food saturation"));
}

}

string EntityTracker::record_observations(EntityRecord& entity, const PlayPacketEvent& event, string_view packet_name, const StructuredPacket& packet) {
    if (event.original.context.direction != PacketDirection::ServerToClient) {
        return {};
    }
    const auto* definition = get_protocol_definition(entity.protocol);
    const auto* dimension_layout = definition && definition->entity_dimensions ? &*definition->entity_dimensions : nullptr;
    string summary;
    auto save = [&](string key, string value) {
        if (value.size() > MAXIMUM_OBSERVATION_VALUE) {
            value.resize(MAXIMUM_OBSERVATION_VALUE - 3);
            value += "...";
        }
        if (!entity.observations.contains(key) && entity.observations.size() >= MAXIMUM_ENTITY_OBSERVATIONS) {
            ++entity.omitted_observations;
            return;
        }
        if (summary.size() < MAXIMUM_OBSERVATION_SUMMARY) {
            summary += (summary.empty() ? "" : ", ") + key + '=' + value;
        }
        entity.observations[move(key)] = {move(value), string(packet_name), event.sequence, event.elapsed_us, false};
    };
    if (packet_name == "update_health") {
        const auto health = number(field(packet.fields, "health"), event.original.payload);
        const auto saturation = number(field(packet.fields, "foodSaturation"), event.original.payload);
        const auto food = field(packet.fields, "food");
        if (!health || !saturation || !food || !food->integer) {
            invalidate_observations(event, packet_name, &packet);
            return "Unreadable vitals; prior observations retained as stale";
        }
        save("Health", decimal(*health));
        save("Food", to_string(*food->integer));
        save("Food saturation", decimal(*saturation));
    }
    if (packet_name == "entity_update_attributes" && dimension_layout) {
        const auto properties = field(packet.fields, "properties");
        if (properties) {
            for (const auto& property : properties->children) {
                const auto* key = field(property.children, "key");
                if (!key || key->integer != dimension_layout->scale_attribute) {
                    continue;
                }
                const auto base = number(field(property.children, "value"), event.original.payload, true);
                const auto* modifiers = field(property.children, "modifiers");
                double added = 0;
                double multiplied_base = 0;
                double multiplied_total = 1;
                bool valid = base.has_value() && modifiers;
                if (modifiers) {
                    for (const auto& modifier : modifiers->children) {
                        if (!modifier.name.starts_with('[')) {
                            continue;
                        }
                        const auto amount = number(field(modifier.children, "amount"), event.original.payload, true);
                        const auto operation = integer(field(modifier.children, "operation"));
                        if (!amount || !operation || *operation > 2) {
                            valid = false;
                            break;
                        }
                        if (*operation == 0) {
                            added += *amount;
                        } else if (*operation == 1) {
                            multiplied_base += *amount;
                        } else {
                            multiplied_total *= 1 + *amount;
                        }
                    }
                }
                const auto scale = (base.value_or(1) + added) * (1 + multiplied_base) * multiplied_total;
                if (!valid || !isfinite(scale)) {
                    invalidate_observations(event, packet_name, &packet);
                    return "Unreadable scale attribute; prior scale retained as stale";
                }
                save("Scale", decimal(std::clamp(scale, 0.0625, 16.0)));
            }
        }
    }
    if (const auto metadata = field(packet.fields, "metadata")) {
        for (const auto& entry : metadata->children) {
            const auto index = integer(field(entry.children, "key"));
            const auto name = index && entity.type_name ? get_entity_metadata_name(entity.protocol, *entity.type_name, *index) : optional<string_view>{};
            if (dimension_layout && name) {
                const std::string_view expected = *name == "width" || *name == "height" || *name == "radius" ? "f32"
                    : *name == "baby" ? "bool" : *name == "client_flags" ? "i8" : *name == "size" ? "varint" : "";
                const auto* value = field(entry.children, "value");
                if (!expected.empty() && (!value || !value->encoding || value->encoding->kind != expected)) {
                    invalidate_observations(event, packet_name, &packet);
                    return "Unexpected dimension metadata encoding; prior metadata retained as stale";
                }
            }
            if (name == "health" && !number(field(entry.children, "value"), event.original.payload)) {
                invalidate_observations(event, packet_name, &packet);
                return "Unexpected health encoding; prior metadata retained as stale";
            }
        }
        for (const auto& entry : metadata->children) {
            if (!entry.name.starts_with('[')) {
                continue;
            }
            const auto index = integer(field(entry.children, "key"));
            const auto value = field(entry.children, "value");
            if (!index || !value) {
                continue;
            }
            const auto name = entity.type_name ? get_entity_metadata_name(entity.protocol, *entity.type_name, *index) : optional<string_view>{};
            if (name == "pose" && supports_observed_viewpoints(entity.protocol)) {
                const auto* serializer = field(entry.children, "type");
                bool pose_encoding = false;
                if (serializer && serializer->encoding && serializer->integer) {
                    const auto choice = serializer->encoding->choices.find(to_string(*serializer->integer));
                    pose_encoding = choice != serializer->encoding->choices.end() && choice->second == "pose";
                }
                const auto pose = integer(value);
                if (pose_encoding && value->encoding && value->encoding->kind == "varint" && pose) {
                    entity.pose = EntityPose{*pose, event.sequence, false};
                    if (entity.local_player) {
                        orientation.pose_intent_changed = false;
                    }
                } else if (entity.pose) {
                    entity.pose->stale = true;
                }
            }
            if (name == "health") {
                const auto health = number(value, event.original.payload);
                save("Health", decimal(*health));
            } else {
                string text = value->children.empty() ? value->value : string{};
                if (text.empty()) {
                    summarize(*value, text);
                }
                save(name ? "Metadata: " + string(*name) : "Metadata #" + to_string(*index), text.empty() ? value->value : text);
            }
        }
    }
    if (packet_name == "entity_equipment") {
        vector<pair<string, string>> updates;
        auto equipment = [&](const vector<PacketField>& fields) {
            const auto slot = integer(field(fields, "slot"));
            const auto item = item_summary(field(fields, "item"), entity.protocol);
            if (!slot || !item) {
                return false;
            }
            updates.emplace_back("Equipment: " + equipment_slot(entity.protocol, *slot), *item);
            return true;
        };
        bool valid = true;
        if (const auto list = field(packet.fields, "equipments")) {
            for (const auto& entry : list->children) {
                if (!equipment(entry.children)) {
                    valid = false;
                    break;
                }
            }
        } else {
            valid = equipment(packet.fields);
        }
        if (!valid) {
            invalidate_observations(event, packet_name, &packet);
            return "Unreadable equipment; prior observations retained as stale";
        }
        for (auto& [key, value] : updates) {
            save(move(key), move(value));
        }
    }
    if (packet_name == "entity_effect" || packet_name == "remove_entity_effect") {
        const auto id = integer(field(packet.fields, "effectId"));
        if (id) {
            const auto name = get_entity_effect_name(entity.protocol, *id);
            const string key = "Effect: " + (name ? string(*name) + " (#" + to_string(*id) + ')' : "#" + to_string(*id));
            string value = "removed (observed)";
            if (packet_name == "entity_effect") {
                const auto amplifier = field(packet.fields, "amplifier");
                const auto duration = field(packet.fields, "duration");
                if (!amplifier || !amplifier->integer || !duration || !duration->integer) {
                    invalidate_observations(event, packet_name, &packet);
                    return {};
                }
                value = "amplifier " + to_string(*amplifier->integer) + " | duration " + to_string(*duration->integer) + " ticks (at receipt)";
            }
            save(key, value);
        } else {
            invalidate_observations(event, packet_name, &packet);
        }
    }
    if (summary.size() > MAXIMUM_OBSERVATION_SUMMARY) {
        summary.resize(MAXIMUM_OBSERVATION_SUMMARY - 3);
        summary += "...";
    }
    return summary;
}

void EntityTracker::invalidate_observations(const PlayPacketEvent& event, string_view packet_name, const StructuredPacket* packet) {
    const string group = group_for(packet_name);
    const bool lifecycle = packet_name == "login" || packet_name == "respawn" || packet_name == "entity_destroy" || packet_name == "destroy_entity" ||
        ((packet_name.starts_with("spawn_entity") || packet_name == "named_entity_spawn") && (!packet || packet->status != StructuredDecodeStatus::Complete));
    if (group.empty() && !lifecycle) {
        return;
    }
    optional<int32_t> id;
    if (packet_name == "update_health") {
        id = local_id;
        if (!id) {
            return;
        }
    } else if (packet && packet_name != "login" && packet_name != "respawn") {
        id = integer(field(packet->fields, "entityId"));
    }
    for (auto& [generation, entity] : entities) {
        if ((entity.state != EntityState::Spawned && entity.state != EntityState::ReferenceOnly) || (id && entity.id != *id)) {
            continue;
        }
        entity.observation_gaps[lifecycle ? "lifetime" : group] = event.sequence;
        if (entity.pose && (lifecycle || group == "metadata")) {
            entity.pose->stale = true;
        }
        for (auto& [key, value] : entity.observations) {
            if (belongs_to(key, lifecycle ? string_view{} : string_view(group))) {
                value.stale = true;
            }
        }
    }
}

}
