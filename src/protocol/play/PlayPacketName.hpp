// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace m1tmc {

std::optional<std::string_view> get_play_packet_name(std::int32_t packet_identifier, const PacketContext& context);

}
