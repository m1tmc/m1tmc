// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

std::string packet_name(const MinecraftPacket& packet, const PacketContext& context);
std::string describe_packet(const MinecraftPacket& packet, const PacketContext& context, const std::function<std::string(std::string_view)>& display_text = {});
std::string compare_packet_fields(const MinecraftPacket& left, const PacketContext& left_context, const MinecraftPacket& right, const PacketContext& right_context);

std::vector<std::string> interpret_packet_bytes(std::span<const std::byte> bytes, bool little_endian = false);
std::string compare_packet_payloads(std::span<const std::byte> original, std::span<const std::byte> edited, std::string_view left_label = "original", std::string_view right_label = "edited");

}
