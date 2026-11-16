// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketFieldMap.hpp"

#include <expected>
#include <string>
#include <string_view>

namespace m1tmc {

std::expected<std::string, std::string> tui_field_input(const MinecraftPacket& packet, const PacketContext& context, const PacketFieldRange& field);
std::string tui_field_expression(const PacketFieldRange& field, std::string_view input);

}
