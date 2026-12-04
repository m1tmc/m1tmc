// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/EntityMetadata.hpp"
#include "research/entities/EntityPackets.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::bit_cast;
using std::byte;
using std::int32_t;
using std::isfinite;
using std::map;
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

using entity_packets::nonnegative_integer;

constexpr size_t MAXIMUM_OBSERVATION_VALUE = 192;
constexpr size_t MAXIMUM_OBSERVATION_SUMMARY = 384;


optional<double> number(const PacketField* value, const vector<byte>& payload, bool wide = false) {
    if (
        !value ||
        !value->encoding ||
        value->encoding->kind != (wide ? "f64" : "f32") ||
        value->length != (wide ? 8 : 4) ||
        value->offset > payload.size() ||
        payload.size() - value->offset < value->length
    ) {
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

string readable_name(string_view name) {
    string result;
    bool capitalize = true;

    for (size_t index = 0; index < name.size(); ++index) {
        auto character = name[index];

        if (character == '_' || character == ' ') {
            result += ' ';
            capitalize = true;
            continue;
        }

        if (
            index &&
            character >= 'A' &&
            character <= 'Z' &&
            name[index - 1] >= 'a' &&
            name[index - 1] <= 'z'
        ) {
            result += ' ';
        }

        if (capitalize && character >= 'a' && character <= 'z') {
            character -= 'a' - 'A';
        }

        result += character;
        capitalize = false;
    }

    return result;
}

optional<unsigned int> byte_mask(const PacketField* value) {
    if (
        !value ||
        !value->integer ||
        !value->encoding ||
        (value->encoding->kind != "i8" && value->encoding->kind != "u8") ||
        *value->integer < -128 ||
        *value->integer > 255
    ) {
        return {};
    }

    return static_cast<unsigned int>(*value->integer) & 255;
}

string flags(unsigned int mask, std::initializer_list<pair<unsigned int, string_view>> names) {
    string result;

    for (const auto& [bit, name] : names) {
        if (mask & bit) {
            result += (result.empty() ? "" : ", ") + string(name);
            mask &= ~bit;
        }
    }

    if (mask) {
        ostringstream unknown;
        unknown << "unknown bits 0x" << std::hex << std::uppercase << mask;
        result += (result.empty() ? "" : ", ") + unknown.str();
    }

    return result.empty() ? "none active (observed)" : result;
}

struct ObservedItem {
    string raw;
    string display;
};

optional<ObservedItem> item_summary(const PacketField* item, int32_t protocol) {
    if (!item || (item->type.find("slot / ") == string::npos && item->type.find("Slot / ") == string::npos)) {
        return {};
    }

    const auto present = find_field_in_anonymous_groups(item->children, "present");
    const auto count = find_field_in_anonymous_groups(item->children, "itemCount");
    auto id = find_field_in_anonymous_groups(item->children, "itemId");

    if (!id) {
        id = find_field_in_anonymous_groups(item->children, "blockId");
    }

    if ((present && present->integer == 0) || (id && id->integer == -1) || (count && count->integer == 0)) {
        return ObservedItem{"empty (observed)", "Empty (observed)"};
    }

    const auto identifier = nonnegative_integer(id);
    const auto amount = nonnegative_integer(count);

    if (!identifier || !amount || *amount == 0) {
        return {};
    }

    const auto name = get_entity_item_name(protocol, *identifier);
    string result = name ? string(*name) + " (#" + to_string(*identifier) + ')' : "item #" + to_string(*identifier);
    string display = name ? readable_name(*name) : "Unknown item #" + to_string(*identifier);
    result += " x" + to_string(*amount);
    display += " x" + to_string(*amount);

    if (const auto damage = find_field_in_anonymous_groups(item->children, "itemDamage"); damage && damage->integer) {
        result += " | damage/data " + to_string(*damage->integer);
        display += " | damage/data " + to_string(*damage->integer);
    }

    for (const string_view key : {"addedComponentCount", "removedComponentCount"}) {
        if (const auto components = find_field_in_anonymous_groups(item->children, key); components && components->integer) {
            result += " | " + string(key == "addedComponentCount" ? "added components " : "removed components ") + to_string(*components->integer);

            if (*components->integer > 0) {
                display += " | " + to_string(*components->integer) + (key == "addedComponentCount" ? " components (inspect packet)" : " removed components");
            }
        }
    }

    return ObservedItem{std::move(result), std::move(display)};
}

optional<EntityObservationMeaning> metadata_meaning(const ProtocolDefinition& definition, string_view name, const PacketField& value, const vector<byte>& payload, string_view serializer, string_view entity_type, const map<string, vector<string>>& registries) {
    const auto protocol = definition.version;
    const auto& layout = definition.entity_metadata;

    if (auto meaning = interpret_entity_metadata(protocol, entity_type, name, serializer, value, registries)) {
        return meaning;
    }

    if (name == "item" || name == "item_stack" || name == "fireworks_item") {
        if (const auto item = item_summary(&value, protocol)) {
            const bool dropped = is_dropped_item_type(protocol, entity_type);
            const string label = dropped ? "Dropped item" : name == "fireworks_item" ? "Firework item" : "Displayed item";

            return EntityObservationMeaning{EntityObservationGroup::Contents, label, item->display, dropped};
        }

        return {};
    }

    if ((name == "effect_particles" && serializer == "particles") || (name == "effect_color" && serializer == "int")) {
        return EntityObservationMeaning{EntityObservationGroup::Effects, "Effect visuals", "observed; named effects cannot be determined from particles"};
    }

    if (!value.encoding) {
        return {};
    }

    const auto mask = byte_mask(&value);

    if (name == "shared_flags" && mask && layout.standard_flags) {
        if (protocol <= 47) {
            return EntityObservationMeaning{
                EntityObservationGroup::State,
                "Entity flags",
                flags(*mask, {
                    {1, "on fire"},
                    {2, "sneaking"},
                    {8, "sprinting"},
                    {32, "invisible"}
                })
            };
        }

        if (protocol < 393) {
            return EntityObservationMeaning{
                EntityObservationGroup::State,
                "Entity flags",
                flags(*mask, {
                    {1, "on fire"},
                    {2, "sneaking"},
                    {8, "sprinting"},
                    {32, "invisible"},
                    {64, "glowing"},
                    {128, "elytra flying"}
                })
            };
        }

        return EntityObservationMeaning{
            EntityObservationGroup::State,
            "Entity flags",
            flags(*mask, {
                {1, "on fire"},
                {2, "sneaking"},
                {8, "sprinting"},
                {16, "swimming"},
                {32, "invisible"},
                {64, "glowing"},
                {128, "elytra flying"}
            })
        };
    }

    if (name == "living_entity_flags" && mask && layout.standard_flags) {
        if (protocol < 393) {
            return EntityObservationMeaning{EntityObservationGroup::State, "Living actions", flags(*mask, {{1, "using item"}, {2, "off hand selected"}})};
        }

        return EntityObservationMeaning{
            EntityObservationGroup::State,
            "Living actions",
            flags(*mask, {
                {1, "using item"},
                {2, "off hand selected"},
                {4, "riptide spin attack"}
            })
        };
    }

    if (name == "player_mode_customisation" && mask && layout.standard_flags) {
        return EntityObservationMeaning{
            EntityObservationGroup::State,
            "Visible skin parts",
            flags(*mask, {
                {1, "cape"},
                {2, "jacket"},
                {4, "left sleeve"},
                {8, "right sleeve"},
                {16, "left trouser leg"},
                {32, "right trouser leg"},
                {64, "hat"}
            })
        };
    }

    if (name == "pose" && serializer == "pose" && value.encoding->kind == "varint") {
        if (layout.poses.empty()) {
            return {};
        }

        const auto pose = nonnegative_integer(&value);
        const string label = pose && static_cast<size_t>(*pose) < layout.poses.size() ? string(layout.poses[*pose]) : "Unknown pose " + value.value;

        return EntityObservationMeaning{EntityObservationGroup::State, "Pose", label};
    }

    if (name == "player_absorption") {
        if (const auto absorption = number(&value, payload)) {
            return EntityObservationMeaning{EntityObservationGroup::Vitals, "Absorption", decimal(*absorption) + " health points"};
        }
    }

    if (value.encoding->kind == "bool" && value.integer && (*value.integer == 0 || *value.integer == 1)) {
        static constexpr pair<string_view, string_view> labels[]{
            {"baby", "Baby"},
            {"silent", "Silent"},
            {"no_gravity", "No gravity"},
            {"custom_name_visible", "Name tag visible"},
            {"effect_ambience", "Ambient effect visuals"},
            {"age_locked", "Age locked"},
            {"from_bucket", "From bucket"},
            {"chest", "Has chest"},
            {"saddle", "Saddled"},
            {"has_egg", "Has egg"},
            {"playing_dead", "Playing dead"},
            {"drowned_conversion", "Converting to drowned"},
            {"immune_to_zombification", "Immune to zombification"},
            {"is_celebrating", "Celebrating"},
            {"is_charging", "Charging"},
            {"is_charging_crossbow", "Charging crossbow"},
            {"is_ignited", "Ignited"},
            {"is_powered", "Powered"},
            {"sheared", "Sheared"}
        };

        for (const auto& [key, label] : labels) {
            if (name == key) {
                const auto group = name == "effect_ambience" ? EntityObservationGroup::Effects : EntityObservationGroup::State;

                return EntityObservationMeaning{group, string(label), *value.integer ? "yes" : "no (observed)"};
            }
        }
    }

    if (
        (name == "arrow_count" || name == "stinger_count" || name == "ticks_frozen") &&
        value.encoding->kind == "varint" &&
        nonnegative_integer(&value)
    ) {
        const string label = name == "arrow_count" ? "Embedded arrows" : name == "stinger_count" ? "Embedded stingers" : "Frozen ticks";

        return EntityObservationMeaning{EntityObservationGroup::State, label, to_string(*value.integer)};
    }

    if (value.encoding->kind == "varint" && value.integer && (name == "air_supply" || name == "score")) {
        return EntityObservationMeaning{
            EntityObservationGroup::State,
            name == "air_supply" ? "Air supply" : "Score",
            to_string(*value.integer) + (name == "air_supply" ? " ticks (observed)" : "")
        };
    }

    if (name == "width" || name == "height" || name == "radius") {
        if (const auto amount = number(&value, payload)) {
            return EntityObservationMeaning{EntityObservationGroup::State, readable_name(name), decimal(*amount) + " blocks"};
        }
    }

    return {};
}

void summarize(const PacketField& value, string& output, size_t depth = 0) {
    if (output.size() >= MAXIMUM_OBSERVATION_VALUE || depth > 8) {
        return;
    }

    if (value.children.empty() || (value.encoding && value.encoding->kind == "string")) {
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
    static constexpr string_view modern[]{
        "main hand",
        "off hand",
        "boots",
        "leggings",
        "chestplate",
        "helmet",
        "body",
        "saddle"
    };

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

string group_for(string_view packet_name) {
    if (
        packet_name == "entity_metadata" ||
        packet_name.starts_with("spawn_entity") ||
        packet_name == "named_entity_spawn"
    ) {
        return "metadata";
    }

    if (packet_name == "entity_equipment") {
        return "equipment";
    }

    if (packet_name == "entity_effect" || packet_name == "remove_entity_effect") {
        return "effects";
    }

    if (packet_name == "entity_update_attributes" || packet_name == "update_attributes") {
        return "attributes";
    }

    if (packet_name == "update_health") {
        return "vitals";
    }

    if (packet_name == "entity_velocity") {
        return "velocity";
    }

    if (
        packet_name == "rel_entity_move" ||
        packet_name == "entity_move_look" ||
        packet_name == "entity_look" ||
        packet_name == "entity_teleport" ||
        packet_name == "sync_entity_position"
    ) {
        return "ground";
    }

    if (packet_name == "set_passengers" || packet_name == "attach_entity") {
        return "relationships";
    }

    if (packet_name == "entity_status") {
        return "status";
    }

    return {};
}

bool belongs_to(string_view key, string_view group) {
    return group.empty() ||
        (group == "metadata" && (key == "Health" || key.starts_with("Metadata"))) ||
        (group == "attributes" && (key == "Scale" || key.starts_with("Attribute:"))) ||
        (group == "velocity" && key == "Velocity") ||
        (group == "relationships" && (key == "Passengers" || key == "Leash holder" || key == "Vehicle")) ||
        (group == "ground" && key == "On ground") ||
        (group == "status" && key == "Entity status") ||
        (group == "equipment" && key.starts_with("Equipment:")) ||
        (group == "effects" && key.starts_with("Effect:")) ||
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

    const auto limit_observation_value = [](string& value) {
        if (value.size() > MAXIMUM_OBSERVATION_VALUE) {
            value.resize(MAXIMUM_OBSERVATION_VALUE - 3);
            value += "...";
        }
    };

    const auto save = [&](string key, string value, optional<EntityObservationMeaning> meaning = {}) -> EntityObservation* {
        limit_observation_value(value);

        if (meaning) {
            limit_observation_value(meaning->value);
        }

        if (entity.observations.size() >= MAXIMUM_ENTITY_OBSERVATIONS && !entity.observations.contains(key)) {
            ++entity.omitted_observations;
            return nullptr;
        }

        if (summary.size() < MAXIMUM_OBSERVATION_SUMMARY) {
            summary += (summary.empty() ? "" : ", ") + (meaning ? meaning->label + '=' + meaning->value : key + '=' + value);
        }

        auto& observation = entity.observations[std::move(key)];
        observation = {std::move(value), string(packet_name), event.sequence, event.elapsed_us, false, std::move(meaning)};

        return &observation;
    };

    if (packet_name == "update_health") {
        const auto health = number(find_field_in_anonymous_groups(packet.fields, "health"), event.original.payload);
        const auto saturation = number(find_field_in_anonymous_groups(packet.fields, "foodSaturation"), event.original.payload);
        const auto food = find_field_in_anonymous_groups(packet.fields, "food");

        if (
            !health ||
            !saturation ||
            !food ||
            !food->integer
        ) {
            invalidate_observations(event, packet_name, &packet);
            return "Unreadable vitals; prior observations retained as stale";
        }

        save("Health", decimal(*health), EntityObservationMeaning{EntityObservationGroup::Vitals, "Health", decimal(*health) + " health points"});
        save("Food", to_string(*food->integer), EntityObservationMeaning{EntityObservationGroup::Vitals, "Food", to_string(*food->integer)});
        save("Food saturation", decimal(*saturation), EntityObservationMeaning{EntityObservationGroup::Vitals, "Food saturation", decimal(*saturation)});
    }

    if (entity.protocol <= 777) {
        if (packet_name == "entity_velocity" || packet_name == "spawn_entity" || packet_name == "spawn_entity_living") {
            if (const auto* velocity = find_field_in_anonymous_groups(packet.fields, "velocity"); velocity && velocity->type == "lpVec3") {
                save("Velocity", velocity->value, EntityObservationMeaning{EntityObservationGroup::State, "Velocity", velocity->value + " blocks/tick (at receipt)"});
            } else if (velocity && velocity->type == "vec3i16 / container") {
                string coordinates;
                bool valid = true;

                for (const auto axis : {"x", "y", "z"}) {
                    const auto* component = find_field_in_anonymous_groups(velocity->children, axis);

                    if (
                        !component ||
                        !component->integer ||
                        !component->encoding ||
                        component->encoding->kind != "i16"
                    ) {
                        valid = false;
                        break;
                    }

                    ostringstream value;
                    value.precision(numeric_limits<double>::max_digits10);
                    value << static_cast<double>(*component->integer) / 8000;
                    coordinates += (coordinates.empty() ? "" : " / ") + value.str();
                }

                if (valid) {
                    save("Velocity", coordinates, EntityObservationMeaning{EntityObservationGroup::State, "Velocity", coordinates + " blocks/tick (at receipt)"});
                }
            }
        }

        if (const auto* ground = find_field_in_anonymous_groups(packet.fields, "onGround");
            ground &&
            ground->encoding &&
            ground->encoding->kind == "bool" &&
            ground->integer
        ) {
            save("On ground", ground->value, EntityObservationMeaning{EntityObservationGroup::State, "On ground", *ground->integer ? "yes" : "no (observed)"});
        }

        if ((packet_name == "entity_status" || packet_name == "set_passengers" || packet_name == "attach_entity") &&
            nonnegative_integer(find_field_in_anonymous_groups(packet.fields, "entityId")) == entity.id) {
            if (packet_name == "entity_status") {
                if (const auto* status = find_field_in_anonymous_groups(packet.fields, "entityStatus"); status && status->integer) {
                    save("Entity status", to_string(*status->integer));
                }
            } else if (packet_name == "set_passengers") {
                if (const auto* passengers = find_field_in_anonymous_groups(packet.fields, "passengers")) {
                    string ids;

                    for (const auto& passenger : passengers->children) {
                        if (passenger.name.starts_with('[')) {
                            summarize(passenger, ids);
                        }
                    }

                    save("Passengers", ids.empty() ? "none (observed)" : ids, EntityObservationMeaning{EntityObservationGroup::Relationships, "Passengers", ids.empty() ? "None (observed)" : ids + " (IDs at receipt)"});
                }
            } else if (const auto* holder = find_field_in_anonymous_groups(packet.fields, "vehicleId"); holder && holder->integer) {
                const auto* leash = find_field_in_anonymous_groups(packet.fields, "leash");
                const string relationship = entity.protocol <= 47 && leash && leash->integer == 0 ? "Vehicle" : "Leash holder";
                save(relationship, to_string(*holder->integer), EntityObservationMeaning{
                    EntityObservationGroup::Relationships,
                    relationship,
                    *holder->integer == -1 ? "Detached (observed)" : "Entity #" + to_string(*holder->integer) + " (ID at receipt)"
                });
            }
        }
    }

    if ((packet_name == "entity_update_attributes" || packet_name == "update_attributes") && dimension_layout) {
        const auto properties = find_field_in_anonymous_groups(packet.fields, "properties");

        if (properties) {
            for (const auto& property : properties->children) {
                const auto* key = find_field_in_anonymous_groups(property.children, "key");

                if (!key || key->integer != dimension_layout->scale_attribute) {
                    continue;
                }

                const auto base = number(find_field_in_anonymous_groups(property.children, "value"), event.original.payload, true);
                const auto* modifiers = find_field_in_anonymous_groups(property.children, "modifiers");
                double added = 0;
                double multiplied_base = 0;
                double multiplied_total = 1;
                bool valid = base.has_value() && modifiers;

                if (modifiers) {
                    for (const auto& modifier : modifiers->children) {
                        if (!modifier.name.starts_with('[')) {
                            continue;
                        }

                        const auto amount = number(find_field_in_anonymous_groups(modifier.children, "amount"), event.original.payload, true);
                        const auto operation = nonnegative_integer(find_field_in_anonymous_groups(modifier.children, "operation"));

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

                const auto observed_scale = decimal(std::clamp(scale, 0.0625, 16.0));
                save("Scale", observed_scale, EntityObservationMeaning{EntityObservationGroup::State, "Scale", observed_scale});
            }
        }
    }

    if (entity.protocol <= 777 && (packet_name == "entity_update_attributes" || packet_name == "update_attributes")) {
        if (const auto* properties = find_field_in_anonymous_groups(packet.fields, "properties")) {
            for (const auto& property : properties->children) {
                const auto* key = find_field_in_anonymous_groups(property.children, "key");

                if (!key) {
                    key = find_field_in_anonymous_groups(property.children, "name");
                }

                if (key) {
                    string raw;
                    summarize(property, raw);
                    save("Attribute: " + key->value, raw);
                }
            }
        }
    }

    if (const auto metadata = find_field_in_anonymous_groups(packet.fields, "metadata")) {
        for (const auto& entry : metadata->children) {
            const auto index = nonnegative_integer(find_field_in_anonymous_groups(entry.children, "key"));
            const auto name = index && entity.type_name ? get_entity_metadata_name(entity.protocol, *entity.type_name, *index) : optional<string_view>{};

            if (!name) {
                continue;
            }

            string_view expected;

            if (dimension_layout) {
                if (*name == "width" || *name == "height" || *name == "radius") {
                    expected = "f32";
                } else if (*name == "baby") {
                    expected = "bool";
                } else if (*name == "client_flags") {
                    expected = "i8";
                } else if (*name == "size") {
                    expected = "varint";
                }
            }

            if (expected.empty() && *name != "health") {
                continue;
            }

            const auto* value = find_field_in_anonymous_groups(entry.children, "value");

            if (!expected.empty() && (!value || !value->encoding || value->encoding->kind != expected)) {
                invalidate_observations(event, packet_name, &packet);
                return "Unexpected dimension metadata encoding; prior metadata retained as stale";
            }

            if (*name == "health" && !number(value, event.original.payload)) {
                invalidate_observations(event, packet_name, &packet);
                return "Unexpected health encoding; prior metadata retained as stale";
            }
        }

        for (const auto& entry : metadata->children) {
            if (!entry.name.starts_with('[')) {
                continue;
            }

            const auto index = nonnegative_integer(find_field_in_anonymous_groups(entry.children, "key"));
            const auto value = find_field_in_anonymous_groups(entry.children, "value");

            if (!index || !value) {
                continue;
            }

            const auto name = entity.type_name ? get_entity_metadata_name(entity.protocol, *entity.type_name, *index) : optional<string_view>{};
            string_view serializer_name;
            const auto* serializer = find_field_in_anonymous_groups(entry.children, "type");

            if (serializer && serializer->encoding && serializer->integer) {
                const auto choice = serializer->encoding->choices.find(to_string(*serializer->integer));

                if (choice != serializer->encoding->choices.end()) {
                    serializer_name = choice->second;
                }
            }

            if (name == "pose" && definition && definition->observed_viewpoints) {
                const auto pose = nonnegative_integer(value);

                if (
                    serializer_name == "pose" &&
                    value->encoding &&
                    value->encoding->kind == "varint" &&
                    pose
                ) {
                    entity.pose = EntityPose{*pose, event.sequence, false};

                    if (entity.local_player) {
                        orientation.pose_intent_changed = false;
                    }
                } else if (entity.pose) {
                    entity.pose->stale = true;
                }
            }

            EntityObservation* observation;

            if (name == "health") {
                const auto health = number(value, event.original.payload);
                const auto text = decimal(*health);
                observation = save("Health", text, EntityObservationMeaning{EntityObservationGroup::Vitals, "Health", text + " health points"});
            } else {
                string text = value->children.empty() ? value->value : string{};

                if (text.empty()) {
                    summarize(*value, text);
                }

                auto key = name ? "Metadata: " + string(*name) : "Metadata #" + to_string(*index);
                optional<EntityObservationMeaning> meaning;

                if (name && definition) {
                    meaning = metadata_meaning(*definition, *name, *value, event.original.payload, serializer_name, *entity.type_name, metadata_registries);
                }

                observation = save(std::move(key), text.empty() ? value->value : std::move(text), std::move(meaning));
            }

            if (observation) {
                observation->metadata_index = *index;
                observation->serializer_id = nonnegative_integer(serializer);
                observation->serializer = serializer_name;
                observation->field_type = value->type;
            }
        }
    }

    if (packet_name == "entity_equipment") {
        struct EquipmentUpdate {
            string slot;
            ObservedItem item;
        };

        vector<EquipmentUpdate> updates;
        auto equipment = [&](const vector<PacketField>& fields) {
            const auto slot = nonnegative_integer(find_field_in_anonymous_groups(fields, "slot"));
            const auto item = item_summary(find_field_in_anonymous_groups(fields, "item"), entity.protocol);

            if (!slot || !item) {
                return false;
            }

            updates.push_back({equipment_slot(entity.protocol, *slot), *item});

            return true;
        };

        bool valid = true;

        if (const auto list = find_field_in_anonymous_groups(packet.fields, "equipments")) {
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

        for (auto& update : updates) {
            save("Equipment: " + update.slot, std::move(update.item.raw), EntityObservationMeaning{EntityObservationGroup::Equipment, readable_name(update.slot), std::move(update.item.display)});
        }
    }

    if (packet_name == "entity_effect" || packet_name == "remove_entity_effect") {
        const auto id = nonnegative_integer(find_field_in_anonymous_groups(packet.fields, "effectId"));

        if (id) {
            const auto name = get_entity_effect_name(entity.protocol, *id);
            const string key = "Effect: " + (name ? string(*name) + " (#" + to_string(*id) + ')' : "#" + to_string(*id));
            string value = "removed (observed)";
            string display = "Removed (observed)";

            if (packet_name == "entity_effect") {
                const auto amplifier = find_field_in_anonymous_groups(packet.fields, "amplifier");
                const auto duration = find_field_in_anonymous_groups(packet.fields, "duration");

                if (
                    !amplifier ||
                    !amplifier->integer ||
                    !duration ||
                    !duration->integer
                ) {
                    invalidate_observations(event, packet_name, &packet);
                    return {};
                }

                value = "amplifier " + to_string(*amplifier->integer) + " | duration " + to_string(*duration->integer) + " ticks (at receipt)";
                auto level = amplifier->integer;

                if (const auto mask = byte_mask(amplifier)) {
                    level = *mask;
                }

                display = level && *level >= 0 && *level <= 255 ? "Level " + to_string(*level + 1) : "Unknown level (amplifier " + amplifier->value + ')';

                if (*duration->integer == -1 && definition && definition->entity_metadata.infinite_effect_duration) {
                    display += " | infinite (at receipt)";
                } else {
                    display += " | " + to_string(*duration->integer) + " ticks (at receipt)";
                }

                auto effect_flags = find_field_in_anonymous_groups(packet.fields, "flags");

                if (!effect_flags) {
                    effect_flags = find_field_in_anonymous_groups(packet.fields, "hideParticles");
                }

                if (effect_flags && effect_flags->integer) {
                    value += " | flags " + to_string(*effect_flags->integer);

                    if (const auto mask = byte_mask(effect_flags); mask && definition && definition->entity_metadata.standard_flags) {
                        display += " | flags: " + flags(*mask, {
                            {1, "ambient"},
                            {2, "particles shown"},
                            {4, "icon shown"},
                            {definition->entity_metadata.effect_keep_fading ? 8u : 0u, "keep fading"}
                        });
                    }
                }
            }

            save(key, value, EntityObservationMeaning{EntityObservationGroup::Effects, name ? readable_name(*name) : "Unknown effect #" + to_string(*id), std::move(display)});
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
    const bool lifecycle =
        packet_name == "login" ||
        packet_name == "respawn" ||
        packet_name == "entity_destroy" ||
        packet_name == "destroy_entity" ||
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
        id = nonnegative_integer(find_field_in_anonymous_groups(packet->fields, "entityId"));
    }

    for (auto& [generation, entity] : entities) {
        if (!is_open(entity.state) || (id && entity.id != *id)) {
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
