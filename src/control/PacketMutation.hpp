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

inline constexpr std::size_t MAXIMUM_MUTATION_FIELD_CHARACTERS = 256;
inline constexpr std::size_t MAXIMUM_MUTATION_VALUE_CHARACTERS = 128;
inline constexpr std::size_t MAXIMUM_MUTATION_RECIPE_CHARACTERS = 8192;

inline constexpr std::string_view PACKET_MUTATION_GENERATOR = "m19.1-1";
inline constexpr std::size_t MAXIMUM_MUTATION_CASES = 64;
inline constexpr std::size_t MAXIMUM_MUTATION_PAYLOAD = 4096;

enum class PacketMutationMode {
    FieldValues,
    FieldBoundaries,
    ByteXor
};

enum class PacketMutationStatus {
    Validated,
    Opaque,
    Rejected,
    Unchanged
};

struct PacketMutationRecipe {
    PacketMutationMode mode = PacketMutationMode::FieldValues;
    std::string field;
    std::vector<std::string> values;
    std::size_t count = 0;
    std::uint64_t seed = 0;
    std::optional<std::size_t> offset;
};

struct PacketMutationSource {
    std::uint64_t draft_id = 0;
    std::uint64_t source_sequence = 0;
    PacketContext context;
    MinecraftPacket packet;
};

struct PacketMutationCase {
    std::size_t index;
    std::string change;
    PacketMutationStatus status = PacketMutationStatus::Rejected;
    std::optional<MinecraftPacket> packet;
    std::string reason;
};

struct PacketMutationBatch {
    std::string id;
    PacketMutationSource source;
    PacketMutationRecipe recipe;
    std::vector<PacketMutationCase> cases;
};

std::expected<PacketMutationRecipe, std::string> parse_packet_mutation_recipe(std::string_view text);
std::string packet_mutation_recipe_text(const PacketMutationRecipe& recipe);

std::expected<PacketMutationBatch, std::string> generate_packet_mutations(const PacketMutationSource& source, const PacketMutationRecipe& recipe);
std::expected<void, std::string> validate_packet_mutations(const PacketMutationBatch& batch);

std::string_view packet_mutation_status_name(PacketMutationStatus status);
bool packet_mutation_can_stage(const PacketMutationCase& item);

}
