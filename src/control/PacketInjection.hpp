// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct PacketSelector {
    PacketDirection direction;
    std::int32_t identifier;
};

std::expected<PacketSelector, std::string> parse_packet_selector(std::string_view direction, std::string_view identifier);

std::expected<std::vector<std::byte>, std::string> encode_injected_packet(
    const MinecraftPacket& packet, const PacketContext& context, std::optional<std::int32_t> compression_threshold);

}
