// SPDX-License-Identifier: MPL-2.0

#include "protocol/EntityType.hpp"

#include "EntityTypeData.hpp"
#include "EntityGeometryData.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;

namespace {

const json& entity_data() {
    static const auto data = json::parse(protocol_data::ENTITY_TYPES);
    return data;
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

optional<std::array<double, 2>> get_entity_type_dimensions(int32_t protocol, string_view type) {
    if (protocol != 772) {
        return {};
    }
    static const auto reference = json::parse(protocol_data::ENTITY_GEOMETRY);
    if (reference.at("format") != 1 || reference.at("protocol") != 772 || reference.at("release") != "1.21.8") {
        return {};
    }
    const auto& dimensions = reference.at("dimensions");
    const auto found = dimensions.find(type);
    return found == dimensions.end() ? optional<std::array<double, 2>>{} : found->get<std::array<double, 2>>();
}

optional<string_view> get_entity_type_name(int32_t protocol, int32_t identifier, bool object_spawn) {
    if (identifier < 0 || !get_protocol_definition(protocol)) {
        return {};
    }
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (version == data.at("protocols").end()) {
        return {};
    }
    const auto& registry = data.at("registries").at(version->get_ref<const string&>());
    const auto& names = registry.at(object_spawn && !registry.at("objects").empty() ? "objects" : "entities");
    const auto found = names.find(to_string(identifier));
    return found == names.end() ? optional<string_view>{} : found->get_ref<const string&>();
}

optional<string_view> get_entity_metadata_name(int32_t protocol, string_view type, int32_t index) {
    if (index < 0 || !get_protocol_definition(protocol)) {
        return {};
    }
    const auto& data = entity_data();
    const auto version = data.at("protocols").find(to_string(protocol));
    if (version == data.at("protocols").end()) {
        return {};
    }
    const auto& metadata = data.at("registries").at(version->get_ref<const string&>()).at("metadata");
    const auto layout = metadata.find(string(type));
    if (layout == metadata.end()) {
        return {};
    }
    const auto& names = data.at("metadata_layouts").at(layout->get_ref<const string&>());
    return static_cast<size_t>(index) < names.size() ? optional<string_view>{names[index].get_ref<const string&>()} : optional<string_view>{};
}

optional<string_view> get_entity_item_name(int32_t protocol, int32_t identifier) {
    return registry_name(protocol, identifier, "items");
}

optional<string_view> get_entity_effect_name(int32_t protocol, int32_t identifier) {
    return registry_name(protocol, identifier, "effects");
}

}
