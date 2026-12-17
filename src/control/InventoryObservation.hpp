// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

namespace m1tmc {

struct StructuredPacket;

void add_inventory_observation(nlohmann::json& packet, const StructuredPacket& decoded);

}
