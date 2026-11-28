// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

std::expected<std::string, std::string> read_packet_json(const MinecraftPacket& packet, const PacketContext& context);
std::expected<std::vector<std::byte>, std::string> edit_packet_json(const MinecraftPacket& packet, const PacketContext& context, std::string_view text);

}
