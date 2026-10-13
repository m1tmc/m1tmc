#pragma once

#include "protocol/PacketContext.hpp"
#include "protocol/ProtocolVersion.hpp"

#include "protocol/configuration/ConfigurationPacketDecodeError.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

inline constexpr PacketContext DEFAULT_CONFIGURATION_CONTEXT{
    MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Configuration, PacketDirection::ClientToServer};

std::expected<std::int32_t, ConfigurationPacketDecodeError> decode_configuration_packet_identifier(std::span<const std::byte> packet_data);
std::expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(
    std::span<const std::byte> packet_data, const PacketContext& context = DEFAULT_CONFIGURATION_CONTEXT);

}
