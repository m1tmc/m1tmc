// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <string_view>

namespace m1tmc::world_detail {

inline const PacketField* field(const std::vector<PacketField>& fields, std::string_view name) {
    const auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& item) { return item.name == name; });

    return found == fields.end() ? nullptr : &*found;
}

}
