// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <set>

namespace m1tmc {

struct PacketFieldPathPart {
    std::string name;
    std::size_t index_count = 0;
};

struct PacketFieldCapability {
    std::vector<PacketFieldPathPart> parts;
    std::string type;
    std::string encoding;
    bool conditional = false;
    bool observed = false;
    std::optional<std::size_t> byte_count;
    bool exact_integer = false;
    std::optional<PacketFieldEncoding> editing;
    std::vector<std::vector<std::string>> availability;

    std::string field_path(std::span<const std::size_t> indices = {}) const;
    std::string property_path(std::span<const std::size_t> indices = {}) const;
    std::optional<std::vector<std::size_t>> indices_for(std::string_view path) const;
};

struct PacketFieldCapabilities {
    bool has_layout = false;
    std::vector<PacketFieldCapability> fields;
    std::set<std::string> unavailable_encodings;
    std::string observation_status;
};

std::string packet_field_property(const std::string& field_path, bool exact_integer = false);
PacketFieldCapabilities discover_packet_fields(std::int32_t identifier, const PacketContext& context);
PacketFieldCapabilities discover_packet_fields(std::int32_t identifier, const PacketContext& context, const MinecraftPacket& sample);
bool packet_field_has_exact_integer(const PacketFieldEncoding& encoding);
std::optional<std::string> packet_exact_integer_text(const PacketField& field);

}
