// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace m1tmc {

enum class ConfigurationPacketDecodeError {
    InvalidPacketData,
    UnexpectedPacketIdentifier,
    TrailingPacketData,
    UnsupportedPacketContext
};

struct ConfigurationRegistryNames {
    std::string registry;
    std::vector<std::string> entries;
};

std::expected<std::int32_t, ConfigurationPacketDecodeError> decode_configuration_packet_identifier(std::span<const std::byte> packet_data);
std::expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(std::span<const std::byte> packet_data, const PacketContext& context);
std::expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(const MinecraftPacket& packet, const PacketContext& context);

std::expected<std::string, std::string> decode_configuration_registry_identifier(std::span<const std::byte> payload);
std::expected<ConfigurationRegistryNames, std::string> decode_configuration_registry_names(std::span<const std::byte> payload);

}
