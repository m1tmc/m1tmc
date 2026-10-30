// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/configuration/ConfigurationPacketDecodeError.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<std::int32_t, ConfigurationPacketDecodeError> decode_configuration_packet_identifier(std::span<const std::byte> packet_data);
std::expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(std::span<const std::byte> packet_data, const PacketContext& context);

std::expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(const MinecraftPacket& packet, const PacketContext& context);

}
