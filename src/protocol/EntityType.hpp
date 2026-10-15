#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace m1tmc {

std::optional<std::string_view> get_entity_type_name(std::int32_t protocol, std::int32_t identifier, bool object_spawn = false);
std::optional<std::string_view> get_entity_metadata_name(std::int32_t protocol, std::string_view type, std::int32_t index);
std::optional<std::string_view> get_entity_item_name(std::int32_t protocol, std::int32_t identifier);
std::optional<std::string_view> get_entity_effect_name(std::int32_t protocol, std::int32_t identifier);

}
