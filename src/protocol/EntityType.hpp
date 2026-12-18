// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace m1tmc {

namespace geometry_data {
struct EntityEyes;
}

std::optional<std::array<double, 2>> get_entity_type_dimensions(std::int32_t protocol, std::string_view type, std::string_view release = {});
std::shared_ptr<const geometry_data::EntityEyes> get_entity_type_eyes(std::int32_t protocol, std::string_view type, std::string_view release);
std::optional<std::string_view> get_entity_type_name(std::int32_t protocol, std::int32_t identifier, bool object_spawn = false, std::optional<std::int32_t> object_data = {});
std::vector<std::string_view> get_entity_type_names(std::int32_t protocol);
std::map<std::int32_t, std::string_view> get_entity_type_registry(std::int32_t protocol);

std::optional<std::string_view> get_entity_metadata_name(std::int32_t protocol, std::string_view type, std::int32_t index);
bool is_dropped_item_type(std::int32_t protocol, std::string_view type);
std::map<std::string_view, std::int32_t> item_identifiers(std::int32_t protocol);
std::optional<std::string_view> get_entity_item_name(std::int32_t protocol, std::int32_t identifier);
std::optional<std::string_view> get_entity_effect_name(std::int32_t protocol, std::int32_t identifier);
const nlohmann::json* get_entity_metadata_semantics(std::int32_t protocol, std::string_view type, std::string_view field, std::string_view serializer);
std::optional<std::string_view> get_entity_metadata_enum(std::string_view name, std::int64_t value);
bool is_entity_metadata_registry(std::string_view name);

}
