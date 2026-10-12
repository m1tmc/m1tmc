#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class StructuredDecodeStatus {
    Complete,
    Partial,
    Unknown,
    Malformed
};

struct PacketFieldEncoding {
    std::string kind;
    std::size_t offset = 0;
    std::size_t length = 0;
    std::size_t bits = 0;
    std::size_t shift = 0;
    std::map<std::string, std::string> choices;
};

struct PacketField {
    std::string name;
    std::string type;
    std::string value;
    std::size_t offset = 0;
    std::size_t length = 0;
    std::optional<std::int64_t> integer;
    std::vector<PacketField> children;
    std::optional<PacketFieldEncoding> encoding;
};

struct StructuredPacket {
    StructuredDecodeStatus status = StructuredDecodeStatus::Unknown;
    std::vector<PacketField> fields;
    std::size_t consumed = 0;
    std::string message;
};

struct StructuredDecodeLimits {
    std::size_t nodes = 512;
    std::size_t depth = 32;
    std::size_t entries = 128;
    std::size_t packet_bytes = 65536;
};

StructuredPacket decode_packet_structure(const MinecraftPacket& packet, const PacketContext& context, StructuredDecodeLimits limits = {});
std::string describe_packet_structure(const StructuredPacket& decoded, std::size_t payload_size);
std::string packet_field_path(std::string_view prefix, std::string_view name);
bool same_packet_field_layout(const std::vector<PacketField>& before, const std::vector<PacketField>& after);

}
