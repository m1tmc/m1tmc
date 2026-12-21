// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/InterfacePackets.hpp"
#include "protocol/data/DisplayBlocks.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

bool world_visual_operation(std::string_view operation);
nlohmann::json world_visual_defaults(std::string_view operation);
std::expected<std::vector<WorldDisplay>, std::string> world_visual_parts(std::string_view operation, const nlohmann::json& options, EffectPosition origin = {});
EffectPosition movement_at(const nlohmann::json& frames, double milliseconds, bool loop = false);
nlohmann::json record_movement(nlohmann::json frames, const nlohmann::json& milliseconds, const nlohmann::json& position);

}
