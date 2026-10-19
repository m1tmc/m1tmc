#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

std::expected<std::vector<std::byte>, std::string> encode_packet_field_value(const PacketFieldEncoding& encoding, std::string_view value, const std::vector<std::byte>& payload);
std::expected<std::vector<std::byte>, std::string> edit_packet_field(const MinecraftPacket& packet, const PacketContext& context, std::string_view expression);
std::expected<bool, std::string> matches_packet_field_condition(const MinecraftPacket& packet, const PacketContext& context, std::string_view expression);

}
