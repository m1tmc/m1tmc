#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, std::string> encode_injected_packet(const MinecraftPacket& packet, const PacketContext& context, std::optional<std::int32_t> compression_threshold);

}
