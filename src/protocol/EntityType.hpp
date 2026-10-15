#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace m1tmc {

std::optional<std::string_view> get_entity_type_name(std::int32_t protocol, std::int32_t identifier, bool object_spawn = false);

}
