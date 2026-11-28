// SPDX-License-Identifier: MPL-2.0

#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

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

constexpr std::size_t MAXIMUM_REGISTRY_IDENTIFIER_BYTES = 256;

}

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

expected<std::string, std::string> decode_configuration_registry_identifier(span<const byte> payload) {
    PacketReader reader(payload);
    const auto name = reader.read_string(MAXIMUM_REGISTRY_IDENTIFIER_BYTES);

    if (!name || name->empty()) {
        return unexpected("Invalid registry identity");
    }

    return *name;
}

expected<ConfigurationRegistryNames, std::string> decode_configuration_registry_names(span<const byte> payload) {
    const StructuredDecodeLimits limits{
        .nodes = 8192,
        .depth = 32,
        .entries = 1024
    };

    if (payload.size() > limits.packet_bytes) {
        return unexpected("Registry packet exceeds the inspection limit");
    }

    PacketReader reader(payload);
    const auto registry = reader.read_string(MAXIMUM_REGISTRY_IDENTIFIER_BYTES);
    const auto count = reader.read_varint();

    if (
        !registry ||
        registry->empty() ||
        !count ||
        *count < 0 ||
        static_cast<std::size_t>(*count) > limits.entries
    ) {
        return unexpected("Invalid registry identity or entry count");
    }

    ConfigurationRegistryNames result{*registry, {}};

    for (int32_t index = 0; index < *count; ++index) {
        const auto name = reader.read_string(MAXIMUM_REGISTRY_IDENTIFIER_BYTES);
        const auto present = reader.read_boolean();

        if (!name || name->empty() || !present) {
            return unexpected("Invalid registry entry");
        }

        if (*present) {
            const auto nbt = decode_nbt_structure(reader.remaining(), limits);

            if (
                nbt.status != StructuredDecodeStatus::Complete ||
                nbt.consumed == 0 ||
                !reader.read_span(nbt.consumed)
            ) {
                return unexpected("Registry entry data is unreadable");
            }
        }

        result.entries.push_back(*name);
    }

    if (reader.has_remaining_data()) {
        return unexpected("Trailing registry packet data");
    }

    return result;
}

}
