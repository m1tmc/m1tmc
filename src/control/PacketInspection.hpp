#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <span>
#include <string>

namespace m1tmc {

std::string packet_name(const MinecraftPacket& packet, const PacketContext& context);
std::string describe_packet(const MinecraftPacket& packet, const PacketContext& context);
std::string compare_packet_payloads(std::span<const std::byte> original, std::span<const std::byte> edited);

}
