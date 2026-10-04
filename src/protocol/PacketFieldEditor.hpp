#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

std::expected<std::vector<std::byte>, std::string> edit_packet_field(const MinecraftPacket& packet, const PacketContext& context, std::string_view expression);

}
