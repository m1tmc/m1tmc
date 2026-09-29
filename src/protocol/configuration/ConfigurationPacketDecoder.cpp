#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include "codec/PacketReader.hpp"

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

namespace {

constexpr int32_t FINISH_CONFIGURATION_PACKET_IDENTIFIER = 0x03;

}

expected<int32_t, ConfigurationPacketDecodeError> decode_configuration_packet_identifier(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(ConfigurationPacketDecodeError::InvalidPacketData);
    }

    return *packet_identifier;
}

expected<void, ConfigurationPacketDecodeError> decode_finish_configuration_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(ConfigurationPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != FINISH_CONFIGURATION_PACKET_IDENTIFIER) {
        return unexpected(ConfigurationPacketDecodeError::UnexpectedPacketIdentifier);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(ConfigurationPacketDecodeError::TrailingPacketData);
    }

    return {};
}

}
