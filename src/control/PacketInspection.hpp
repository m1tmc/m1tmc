#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <span>
#include <string>
#include <vector>

namespace m1tmc {

std::vector<std::string> interpret_packet_bytes(std::span<const std::byte> bytes, bool little_endian = false);

std::string packet_name(const MinecraftPacket& packet, const PacketContext& context);
std::string describe_packet(const MinecraftPacket& packet, const PacketContext& context);
std::string compare_packet_payloads(std::span<const std::byte> original, std::span<const std::byte> edited);

}
