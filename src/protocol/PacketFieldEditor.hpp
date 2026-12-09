// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <string_view>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_PACKET_FIELD_ASSIGNMENTS = 16;

struct PacketFieldAssignment {
    std::string field;
    nlohmann::json value;
};

std::string packet_field_value_type(const PacketFieldEncoding& encoding);
std::expected<std::vector<std::byte>, std::string> encode_packet_field_value(const PacketFieldEncoding& encoding, std::string_view value, const std::vector<std::byte>& payload);
std::expected<void, std::string> validate_packet_field_literal(PacketFieldEncoding encoding, std::string_view value);

std::expected<std::vector<std::byte>, std::string> edit_packet_fields(const MinecraftPacket& packet, const PacketContext& context, const std::vector<PacketFieldAssignment>& assignments, std::size_t payload_limit = 65536);
std::expected<std::vector<std::byte>, std::string> edit_packet_field(const MinecraftPacket& packet, const PacketContext& context, std::string_view expression);
std::expected<bool, std::string> matches_packet_field_condition(const MinecraftPacket& packet, const PacketContext& context, std::string_view expression);

}
