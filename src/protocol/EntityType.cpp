// SPDX-License-Identifier: MPL-2.0

#include "protocol/EntityType.hpp"

#include "EntityTypeData.hpp"
#include "LocalGeometry.hpp"
#include "LocalEntityReference.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;

namespace {

bool contains_string(const json& values, string_view value) {
    return values.is_array() && std::any_of(values.begin(), values.end(), [value](const json& entry) {
        return entry.is_string() && string_view(entry.get_ref<const string&>()) == value;
    });
}

const json& entity_data() {
    static const auto data = json::parse(protocol_data::ENTITY_TYPES);
    return data;
}

const json* metadata_layout(int32_t protocol, string_view type) {
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (version == data.at("protocols").end()) {
        return nullptr;
    }
    const auto& metadata = data.at("registries").at(version->get_ref<const string&>()).at("metadata");
    const auto layout = metadata.find(string(type));
    return layout == metadata.end() ? nullptr : &data.at("metadata_layouts").at(layout->get_ref<const string&>());
}

optional<string_view> registry_name(int32_t protocol, int32_t identifier, string_view kind) {
    if (identifier < 0 || !get_protocol_definition(protocol)) {
        return {};
    }
    const auto& data = entity_data();
    const auto& versions = data.at(string(kind) + "_protocols");
    const auto version = versions.find(to_string(protocol));
    if (version == versions.end()) {
        return {};
    }
    const auto& names = data.at(string(kind) + "_registries").at(version->get_ref<const string&>()).at("names");
    const auto found = names.find(to_string(identifier));
    return found == names.end() ? optional<string_view>{} : found->get_ref<const string&>();
}

}

const GeometryDatasetVersion* builtin_entity_geometry_version(std::int32_t protocol, std::string_view release) {
    static const auto versions = [] {
        std::map<std::pair<std::int32_t, std::string>, GeometryDatasetVersion> result;
        const auto& data = entity_data();
        const auto references = data.find("reference_geometry");
        if (references == data.end()) {
            return result;
        }
        for (const auto& [release, reference] : references->at("releases").items()) {
            const auto protocol = reference.at("protocol").get<std::int32_t>();
            result.emplace(std::pair{protocol, release}, GeometryDatasetVersion{protocol, release});
        }
        return result;
    }();
    const auto found = versions.find({protocol, std::string(release)});
    return found != versions.end() ? &found->second : nullptr;
}

optional<std::array<double, 2>> get_entity_type_dimensions(int32_t protocol, string_view type, string_view release) {
    const auto* definition = get_protocol_definition(protocol);
    if (!definition) {
        return {};
    }
    if (!release.empty()) {
        if (const auto geometry = available_local_geometry(protocol, release)) {
            const auto found = geometry->entities.find(type);
            if (found != geometry->entities.end()) {
                return found->second;
            }
        }
        if (const auto reference = local_entity_reference(protocol, release)) {
            const auto found = reference->entities.find(type);
            return found != reference->entities.end() ? optional{found->second} : std::nullopt;
        }
    }
    const auto& data = entity_data();
    const auto references = data.find("reference_geometry");
    optional<std::array<double, 2>> result;
    if (references == data.end()) {
        if (!release.empty()) {
            return {};
        }
        for (const auto& version : definition->minecraft_releases) {
            const auto reference = local_entity_reference(protocol, version);
            if (!reference) {
                return {};
            }
            const auto found = reference->entities.find(type);
            if (found == reference->entities.end() || (result && *result != found->second)) {
                return {};
            }
            result = found->second;
        }
        return result;
    }
    for (const auto& [version, reference] : references->at("releases").items()) {
        if (reference.at("protocol") != protocol || (!release.empty() && version != release)) {
            continue;
        }
        const auto& dimensions = references->at("tables").at(reference.at("table").get_ref<const string&>());
        const auto found = dimensions.find(string(type));
        if (found == dimensions.end()) {
            return {};
        }
        const auto value = found->get<std::array<double, 2>>();
        if (result && *result != value) {
            return {};
        }
        result = value;
    }
    if (release.empty() && result) {
        for (const auto& version : definition->minecraft_releases) {
            if (const auto reference = local_entity_reference(protocol, version)) {
                const auto found = reference->entities.find(type);
                if (found == reference->entities.end() || found->second != *result) {
                    return {};
                }
            }
        }
    }
    return result;
}

optional<string_view> get_entity_type_name(int32_t protocol, int32_t identifier, bool object_spawn, optional<int32_t> object_data) {
    if (identifier < 0 || !get_protocol_definition(protocol)) {
        return {};
    }
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (version == data.at("protocols").end()) {
        return {};
    }
    const auto& registry = data.at("registries").at(version->get_ref<const string&>());
    if (object_spawn && object_data && registry.contains("object_variants")) {
        const auto variants = registry.at("object_variants").find(to_string(identifier));
        if (variants != registry.at("object_variants").end()) {
            const auto found = variants->find(to_string(*object_data));
            return found == variants->end() ? optional<string_view>{} : found->get_ref<const string&>();
        }
    }
    const auto& names = registry.at(object_spawn && !registry.at("objects").empty() ? "objects" : "entities");
    const auto found = names.find(to_string(identifier));
    return found == names.end() ? optional<string_view>{} : found->get_ref<const string&>();
}

bool is_dropped_item_type(int32_t protocol, string_view type) {
    return get_protocol_definition(protocol) && (type == "item" || type == "Item" || type == "item_stack");
}

std::vector<string_view> get_entity_type_names(int32_t protocol) {
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (!get_protocol_definition(protocol) || version == data.at("protocols").end()) {
        return {};
    }
    const auto& registry = data.at("registries").at(version->get_ref<const string&>());
    std::set<string_view> names;
    for (const auto kind : {"entities", "objects"}) {
        for (const auto& value : registry.at(kind)) {
            names.insert(value.get_ref<const string&>());
        }
    }
    if (registry.contains("object_variants")) {
        for (const auto& variants : registry.at("object_variants")) {
            for (const auto& value : variants) {
                names.insert(value.get_ref<const string&>());
            }
        }
    }
    return {names.begin(), names.end()};
}

std::map<int32_t, string_view> get_entity_type_registry(int32_t protocol) {
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (!get_protocol_definition(protocol) || version == data.at("protocols").end()) {
        return {};
    }
    std::map<int32_t, string_view> result;
    for (const auto& [id, name] : data.at("registries").at(version->get_ref<const string&>()).at("entities").items()) {
        result.emplace(std::stoi(id), name.get_ref<const string&>());
    }
    return result;
}

optional<string_view> get_entity_metadata_name(int32_t protocol, string_view type, int32_t index) {
    const auto* definition = get_protocol_definition(protocol);
    if (index < 0 || !definition) {
        return {};
    }
    if (is_dropped_item_type(protocol, type) && definition->entity_metadata.legacy_item_index == index) {
        return "item";
    }
    const auto* names = metadata_layout(protocol, type);
    if (!names || static_cast<size_t>(index) >= names->size() || !(*names)[index].is_string()) {
        return {};
    }
    return (*names)[index].get_ref<const string&>();
}

optional<string_view> get_entity_item_name(int32_t protocol, int32_t identifier) {
    return registry_name(protocol, identifier, "items");
}

optional<string_view> get_entity_effect_name(int32_t protocol, int32_t identifier) {
    return registry_name(protocol, identifier, "effects");
}

const json* get_entity_metadata_semantics(int32_t protocol, string_view type, string_view field, string_view serializer) {
    if (!get_protocol_definition(protocol) || !entity_data().contains("metadata_semantics")) {
        return nullptr;
    }
    const auto* layout = metadata_layout(protocol, type);
    if (!layout || !contains_string(*layout, field)) {
        return nullptr;
    }
    const auto& semantics = entity_data().at("metadata_semantics");
    const auto rules = semantics.at("fields").find(string(field));
    if (rules == semantics.at("fields").end()) {
        return nullptr;
    }
    for (const auto& rule : *rules) {
        if (protocol < rule.at("minimum_protocol").get<int32_t>() || protocol > rule.at("maximum_protocol").get<int32_t>()) {
            continue;
        }
        const auto& serializers = rule.at("serializers");
        const auto& entities = rule.at("entities");
        if (contains_string(serializers, serializer) && (entities.empty() || contains_string(entities, type))) {
            return &rule;
        }
    }
    return nullptr;
}

optional<string_view> get_entity_metadata_enum(string_view name, std::int64_t value) {
    const auto& enums = entity_data().at("metadata_semantics").at("enums");
    const auto entries = enums.find(string(name));
    if (entries == enums.end()) {
        return {};
    }
    const auto found = entries->find(to_string(value));
    return found == entries->end() ? optional<string_view>{} : found->get_ref<const string&>();
}

bool is_entity_metadata_registry(string_view name) {
    const auto& registries = entity_data().at("metadata_semantics").at("registries");
    return contains_string(registries, name);
}

}
