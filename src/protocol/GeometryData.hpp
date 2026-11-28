// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_ENTITY_GEOMETRY_BYTES = 128 * 1024;

namespace geometry_data {

using EntityDimensions = std::map<std::string, std::array<double, 2>, std::less<>>;

std::string read_file(const std::filesystem::path& file, std::size_t limit);
nlohmann::json parse_entities(std::string_view text);
EntityDimensions decode_dimensions(const nlohmann::json& dimensions, std::int32_t protocol, bool partial);

}

}
