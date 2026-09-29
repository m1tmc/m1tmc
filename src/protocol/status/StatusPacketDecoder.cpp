#include "protocol/status/StatusPacketDecoder.hpp"

#include "codec/PacketReader.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::size_t;
using std::span;
using std::unexpected;

namespace {

constexpr int32_t STATUS_INFORMATION_PACKET_IDENTIFIER = 0x00;
constexpr int32_t STATUS_PING_PACKET_IDENTIFIER = 0x01;
constexpr size_t MAXIMUM_STATUS_RESPONSE_BYTE_COUNT = 131'068;

}

expected<StatusPacketType, StatusPacketDecodeError> decode_status_packet_type(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier == STATUS_INFORMATION_PACKET_IDENTIFIER) {
        return StatusPacketType::StatusInformation;
    }

    if (*packet_identifier == STATUS_PING_PACKET_IDENTIFIER) {
        return StatusPacketType::Ping;
    }

    return unexpected(StatusPacketDecodeError::UnexpectedPacketIdentifier);
}

expected<void, StatusPacketDecodeError> decode_status_request_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != STATUS_INFORMATION_PACKET_IDENTIFIER) {
        return unexpected(StatusPacketDecodeError::UnexpectedPacketIdentifier);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(StatusPacketDecodeError::TrailingPacketData);
    }

    return {};
}

expected<StatusResponsePacket, StatusPacketDecodeError> decode_status_response_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != STATUS_INFORMATION_PACKET_IDENTIFIER) {
        return unexpected(StatusPacketDecodeError::UnexpectedPacketIdentifier);
    }

    auto response_json = packet_reader.read_string(MAXIMUM_STATUS_RESPONSE_BYTE_COUNT);

    if (!response_json) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(StatusPacketDecodeError::TrailingPacketData);
    }

    return StatusResponsePacket{move(*response_json)};
}

expected<StatusPingPacket, StatusPacketDecodeError> decode_status_ping_packet(span<const byte> packet_data) {
    PacketReader packet_reader(packet_data);
    const auto packet_identifier = packet_reader.read_varint();

    if (!packet_identifier) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (*packet_identifier != STATUS_PING_PACKET_IDENTIFIER) {
        return unexpected(StatusPacketDecodeError::UnexpectedPacketIdentifier);
    }

    const auto payload = packet_reader.read_signed_64_bit_integer();

    if (!payload) {
        return unexpected(StatusPacketDecodeError::InvalidPacketData);
    }

    if (packet_reader.has_remaining_data()) {
        return unexpected(StatusPacketDecodeError::TrailingPacketData);
    }

    return StatusPingPacket{*payload};
}

}
