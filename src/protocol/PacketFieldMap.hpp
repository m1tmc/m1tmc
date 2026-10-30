// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

namespace m1tmc {

struct PacketFieldRange {
    std::string path;
    std::string type;
    std::string value;
    std::size_t offset = 0;
    std::size_t length = 0;
    std::optional<PacketFieldEncoding> encoding;
};

struct PacketFieldMap {
    StructuredDecodeStatus status = StructuredDecodeStatus::Unknown;
    std::size_t consumed = 0;
    std::string message;
    std::vector<PacketFieldRange> fields;
};

PacketFieldMap make_packet_field_map(const MinecraftPacket& packet, const PacketContext& context);
std::uint8_t packet_field_byte_mask(const PacketFieldRange& field, std::size_t offset);
std::vector<std::size_t> packet_fields_overlapping(const PacketFieldMap& map, std::size_t offset, std::size_t length);

}
