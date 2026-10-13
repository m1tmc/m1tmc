#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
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
    const auto expected_identifier = get_finish_configuration_identifier(context);
    if (!expected_identifier) {
        return unexpected(ConfigurationPacketDecodeError::UnsupportedPacketContext);
    }
    PacketReader packet_reader(packet_data);

    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(ConfigurationPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != *expected_identifier) {
        return unexpected(ConfigurationPacketDecodeError::UnexpectedPacketIdentifier);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(ConfigurationPacketDecodeError::TrailingPacketData);
    }

    return {};
}

}
