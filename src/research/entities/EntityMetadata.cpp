// SPDX-License-Identifier: MPL-2.0

#include "research/EntityMetadata.hpp"

#include "protocol/BlockState.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <limits>
#include <sstream>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::int64_t;
using std::map;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_ENTITY_REGISTRY_BYTES = 256 * 1024;

const PacketField* child(const PacketField& value, string_view name) {
    for (const auto& field : value.children) {
        if (field.name == name) {
            return &field;
        }
    }

    return nullptr;
}

void append(string& result, string_view value) {
    if (!result.empty()) {
        result += "; ";
    }

    result += value;
}

string enum_label(string_view name, int64_t id) {
    const auto label = get_entity_metadata_enum(name, id);

    return label ? string(*label) : "Unknown value " + to_string(id);
}

string identifier_label(string_view name) {
    if (!name.starts_with("minecraft:")) {
        return string(name);
    }

    string result(name.substr(string_view("minecraft:").size()));
    bool capitalize = true;

    for (auto& character : result) {
        if (character == '_') {
            character = ' ';
            capitalize = true;
        } else {
            if (capitalize && character >= 'a' && character <= 'z') {
                character -= 'a' - 'A';
            }

            capitalize = false;
        }
    }

    return result;
}

string registry_label(const map<string, vector<string>>& registries, string_view registry, int64_t id, string_view fallback = {}) {
    const auto found = registries.find(string(registry));

    if (found != registries.end()) {
        if (id >= 0 && static_cast<uint64_t>(id) < found->second.size()) {
            return identifier_label(found->second[static_cast<size_t>(id)]);
        }
    } else if (!fallback.empty()) {
        if (const auto name = get_entity_metadata_enum(fallback, id)) {
            return string(*name);
        }
    }

    return string(registry) + " #" + to_string(id) + " (identity unavailable)";
}

optional<string> optional_value(const PacketField& value) {
    const auto* present = child(value, "present");
    const auto* contents = child(value, "value");

    if (present && present->integer == 0) {
        return "Not set (observed)";
    }

    if (present && present->integer == 1 && contents) {
        if (!contents->value.empty()) {
            return contents->value;
        }

        string result;

        for (const auto& field : contents->children) {
            append(result, field.name + ": " + field.value);
        }

        return result.empty() ? optional<string>{} : result;
    }

    return {};
}

optional<string> packed_value(const PacketField& value, const json& rule) {
    if (!value.integer || !value.encoding) {
        return {};
    }

    const bool byte = value.encoding->kind == "i8";

    if (
        (byte && (*value.integer < -128 || *value.integer > 127)) ||
        (!byte && (
            value.encoding->kind != "varint" ||
            *value.integer < std::numeric_limits<int32_t>::min() ||
            *value.integer > std::numeric_limits<int32_t>::max()
        ))
    ) {
        return {};
    }

    uint64_t remaining = static_cast<uint64_t>(*value.integer) & (byte ? 255 : 0xffffffffULL);
    string result;

    if (rule.contains("parts")) {
        for (const auto& part : rule.at("parts")) {
            const auto mask = part.at("mask").get<uint64_t>();
            const auto id = static_cast<int64_t>((remaining & mask) >> part.at("shift").get<unsigned int>());
            append(result, part.at("label").get<string>() + ": " + enum_label(part.at("enum").get<string>(), id));
            remaining &= ~mask;
        }
    }

    if (rule.contains("flags")) {
        for (const auto& flag : rule.at("flags")) {
            const auto mask = flag.at("mask").get<uint64_t>();

            if (remaining & mask) {
                append(result, flag.at("label").get_ref<const string&>());
                remaining &= ~mask;
            }
        }
    }

    if (remaining) {
        std::ostringstream unknown;
        unknown << "unknown bits 0x" << std::hex << std::uppercase << remaining;
        append(result, unknown.str());
    }

    return result.empty() ? "none active (observed)" : result;
}

}

optional<EntityObservationMeaning> interpret_entity_metadata(int32_t protocol, string_view type, string_view name, string_view serializer, const PacketField& value, const map<string, vector<string>>& registries) {
    const auto* rule = get_entity_metadata_semantics(protocol, type, name, serializer);

    if (!rule) {
        return {};
    }

    const auto kind = rule->at("kind").get<string>();
    optional<string> result;

    if (kind == "enum" && value.integer) {
        result = enum_label(rule->at("enum").get<string>(), *value.integer);
    } else if (kind == "flags" || kind == "packed") {
        result = packed_value(value, *rule);
    } else if (kind == "boolean" && value.integer && (*value.integer == 0 || *value.integer == 1)) {
        result = *value.integer ? "yes" : "no (observed)";
    } else if (kind == "number" && value.integer) {
        result = to_string(*value.integer);

        if (rule->contains("unit")) {
            *result += ' ' + rule->at("unit").get<string>();
        }
    } else if (kind == "block" && value.integer) {
        const bool absent = serializer == "optional_block_state" && *value.integer == 0;
        const auto id = *value.integer - (serializer == "optional_block_state" ? 1 : 0);

        if (absent) {
            result = "Not set (observed)";
        } else if (id >= 0 && id <= std::numeric_limits<std::uint16_t>::max()) {
            const auto mapping = available_block_states();
            const auto* identity = mapping ? mapping->find(protocol, static_cast<std::uint16_t>(id)) : nullptr;

            if (identity) {
                result = identifier_label(identity->name);

                for (const auto& [property, content] : identity->properties) {
                    *result += " | " + property + '=' + content;
                }
            }
        }

        if (!result) {
            result = "Unknown block state #" + to_string(id);
        }
    } else if (kind == "registry") {
        const auto* reference = child(value, "variantId");
        const auto id = reference ? reference->integer : value.integer;

        if (id) {
            const auto fallback = protocol <= rule->value("static_through", 0) ? rule->value("static_enum", string{}) : string{};
            result = registry_label(registries, rule->at("registry").get<string>(), *id, fallback);
        } else {
            result = "Inline registry value (see raw metadata)";
        }
    } else if (kind == "villager") {
        const auto* variant = child(value, "villagerType");
        const auto* profession = child(value, "villagerProfession");
        const auto* level = child(value, "level");

        if (
            variant &&
            profession &&
            level &&
            variant->integer &&
            profession->integer &&
            level->integer
        ) {
            result = enum_label("villager_type", *variant->integer) + " | " + enum_label("villager_profession", *profession->integer) + " | " +
                enum_label("villager_level", *level->integer) + " (level " + to_string(*level->integer) + ')';
        }
    } else if (kind == "optional") {
        result = optional_value(value);

        if (!result && serializer == "block_pos") {
            string position = value.value;

            if (position.empty()) {
                for (const auto& field : value.children) {
                    append(position, field.name + ": " + field.value);
                }
            }

            result = position;
        }
    } else if (kind == "reference" && value.integer) {
        if (*value.integer == 0) {
            result = "Not set (observed)";
        } else if (*value.integer > 0) {
            result = "Entity #" + to_string(*value.integer - rule->value("bias", 1));
        } else {
            result = "Invalid entity reference " + to_string(*value.integer);
        }
    } else if (kind == "vector") {
        string coordinates;

        for (const auto& field : value.children) {
            append(coordinates, field.name + ": " + field.value);
        }

        if (!coordinates.empty()) {
            result = coordinates;
        }
    }

    if (!result || result->empty()) {
        return {};
    }

    const auto category = rule->at("group").get<string>();
    auto group = EntityObservationGroup::State;

    if (category == "appearance") {
        group = EntityObservationGroup::Appearance;
    } else if (category == "relationships") {
        group = EntityObservationGroup::Relationships;
    } else if (category == "equipment") {
        group = EntityObservationGroup::Equipment;
    }

    return EntityObservationMeaning{group, rule->at("label").get<string>(), std::move(*result)};
}

void EntityTracker::record_metadata_configuration(const PlayPacketEvent& event) {
    if (
        event.origin != PlayPacketOrigin::Received ||
        event.injected ||
        event.delivery ||
        event.interception ||
        event.replay_of ||
        event.draft_id
    ) {
        return;
    }

    const auto* definition = get_protocol_definition(event.original.context.protocol_version);

    if (!definition || !definition->entity_metadata.configuration_registry_data) {
        return;
    }

    if (
        viewpoint_session != event.session_id ||
        viewpoint_protocol != event.original.context.protocol_version ||
        viewpoint_generation != event.protocol_generation.value_or(0)
    ) {
        if (!entities.empty()) {
            record_gap(event.sequence, "Configuration identity changed");
        }

        metadata_registries.clear();
        metadata_configuration_finished = false;
        viewpoint_session = event.session_id;
        viewpoint_protocol = event.original.context.protocol_version;
        viewpoint_generation = event.protocol_generation.value_or(0);
    }

    if (event.decode_error || event.dropped_events_before) {
        metadata_registries.clear();
        metadata_configuration_finished = false;
        return;
    }

    if (get_finish_configuration_identifier(event.original.context) == event.original.identifier) {
        metadata_configuration_finished = event.original.payload.empty();
        return;
    }

    if (event.original.context.direction != PacketDirection::ServerToClient ||
        definition->entity_metadata.configuration_registry_data != event.original.identifier) {
        return;
    }

    const auto identifier = decode_configuration_registry_identifier(event.original.payload);

    if (!identifier) {
        metadata_registries.clear();
        return;
    }

    if (!is_entity_metadata_registry(*identifier)) {
        return;
    }

    const auto registry = decode_configuration_registry_names(event.original.payload);

    if (!registry) {
        metadata_registries.erase(*identifier);
        return;
    }

    size_t bytes = 0;

    for (const auto& [name, entries] : metadata_registries) {
        if (name != registry->registry) {
            for (const auto& entry : entries) {
                bytes += entry.size() + sizeof(string);
            }
        }
    }

    for (const auto& name : registry->entries) {
        bytes += name.size() + sizeof(string);
    }

    if (bytes > MAXIMUM_ENTITY_REGISTRY_BYTES) {
        metadata_registries.erase(registry->registry);
        return;
    }

    metadata_registries[registry->registry] = registry->entries;
}

}
