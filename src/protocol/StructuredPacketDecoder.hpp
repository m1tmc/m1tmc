// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <array>
#include <expected>
#include <map>
#include <optional>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr unsigned int NBT_TAG_END = 0;
inline constexpr unsigned int NBT_TAG_BYTE = 1;
inline constexpr unsigned int NBT_TAG_SHORT = 2;
inline constexpr unsigned int NBT_TAG_INT = 3;
inline constexpr unsigned int NBT_TAG_LONG = 4;
inline constexpr unsigned int NBT_TAG_FLOAT = 5;
inline constexpr unsigned int NBT_TAG_DOUBLE = 6;
inline constexpr unsigned int NBT_TAG_BYTE_ARRAY = 7;
inline constexpr unsigned int NBT_TAG_STRING = 8;
inline constexpr unsigned int NBT_TAG_LIST = 9;
inline constexpr unsigned int NBT_TAG_COMPOUND = 10;
inline constexpr unsigned int NBT_TAG_INT_ARRAY = 11;
inline constexpr unsigned int NBT_TAG_LONG_ARRAY = 12;

enum class StructuredDecodeStatus { Complete, Partial, Unknown, Malformed };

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
    std::optional<PacketFieldEncoding> read_encoding;
    std::optional<std::array<double, 3>> vector_value;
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

StructuredPacket decode_nbt_structure(std::span<const std::byte> bytes, StructuredDecodeLimits limits = {}, bool named = false);
StructuredPacket decode_packet_structure(const MinecraftPacket& packet, const PacketContext& context, StructuredDecodeLimits limits = {});
std::string describe_packet_structure(const StructuredPacket& decoded, std::size_t payload_size, const std::function<std::string(std::string_view)>& display_text = {}, bool include_ranges = true);
const PacketField* find_field_in_anonymous_groups(std::span<const PacketField> fields, std::string_view name);
std::string packet_field_path(std::string_view prefix, std::string_view name);
std::expected<const PacketField*, std::string> find_packet_field(std::span<const PacketField> fields, std::string_view path);
bool same_packet_field_layout(const std::vector<PacketField>& before, const std::vector<PacketField>& after);

}
