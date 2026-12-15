// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_VARIATION_FIELD_CHARACTERS = 256;
inline constexpr std::size_t MAXIMUM_VARIATION_VALUE_CHARACTERS = 128;
inline constexpr std::size_t MAXIMUM_VARIATION_RECIPE_CHARACTERS = 8192;

inline constexpr std::string_view PACKET_VARIATION_GENERATOR = "m19.1-1";
inline constexpr std::size_t MAXIMUM_VARIATION_CASES = 64;
inline constexpr std::size_t MAXIMUM_VARIATION_PAYLOAD = 4096;

enum class PacketVariationMode {
    FieldValues,
    FieldBoundaries,
    ByteXor
};

enum class PacketVariantStatus {
    Validated,
    Opaque,
    Rejected,
    Unchanged
};

struct PacketVariationSettings {
    PacketVariationMode mode = PacketVariationMode::FieldValues;
    std::string field;
    std::vector<std::string> values;
    std::size_t count = 0;
    std::uint64_t seed = 0;
    std::optional<std::size_t> offset;
};

struct PacketVariationSource {
    std::uint64_t draft_id = 0;
    std::uint64_t source_sequence = 0;
    PacketContext context;
    MinecraftPacket packet;
};

struct PacketVariant {
    std::size_t index;
    std::string change;
    PacketVariantStatus status = PacketVariantStatus::Rejected;
    std::optional<MinecraftPacket> packet;
    std::string reason;
};

struct PacketVariantBatch {
    std::string id;
    PacketVariationSource source;
    PacketVariationSettings recipe;
    std::vector<PacketVariant> cases;
};

std::expected<PacketVariationSettings, std::string> parse_packet_variation_settings(std::string_view text);
std::string packet_variation_settings_text(const PacketVariationSettings& recipe);

std::expected<PacketVariantBatch, std::string> generate_packet_variants(const PacketVariationSource& source, const PacketVariationSettings& recipe);
std::expected<void, std::string> validate_packet_variants(const PacketVariantBatch& batch);

std::string_view packet_variant_status_name(PacketVariantStatus status);
bool packet_variant_can_stage(const PacketVariant& item);

}
