// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <expected>
#include <stop_token>

namespace m1tmc {

struct WorldBlockRegion;
struct WorldSnapshot;

inline constexpr std::size_t MAXIMUM_REGION_CELLS = 1024 * 1024;
inline constexpr std::size_t MAXIMUM_REGION_BYTES = 320 * 1024;

std::expected<nlohmann::json, std::string> observe_region(const WorldSnapshot& world, const WorldBlockRegion& bounds, std::stop_token stop = {});

}
