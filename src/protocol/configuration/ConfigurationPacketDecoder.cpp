// SPDX-License-Identifier: MPL-2.0

#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::span;
using std::unexpected;

expected<int32_t, ConfigurationPacketDecodeError> decode_configuration_packet_identifier(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(ConfigurationPacketDecodeError::InvalidPacketData);
    }

    return *packet_identifier;
}

expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(span<const byte> packet_data, const PacketContext& context) {
    const auto packet = decode_minecraft_packet(packet_data);
    if (!packet) {
        return unexpected(ConfigurationPacketDecodeError::InvalidPacketData);
    }
    return decode_finish_configuration_packet(*packet, context);
}

expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(const MinecraftPacket& packet, const PacketContext& context) {
    const auto expected_identifier = get_finish_configuration_identifier(context);
    if (!expected_identifier) {
        return unexpected(ConfigurationPacketDecodeError::UnsupportedPacketContext);
    }
    if (packet.identifier != *expected_identifier) {
        return unexpected(ConfigurationPacketDecodeError::UnexpectedPacketIdentifier);
    }
    if (!packet.payload.empty()) {
        return unexpected(ConfigurationPacketDecodeError::TrailingPacketData);
    }
    return {};
}

}
