// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketMutation.hpp"

#include <filesystem>

namespace m1tmc {

std::expected<std::string, std::string> serialize_packet_mutations(const PacketMutationBatch& batch);
std::expected<PacketMutationBatch, std::string> parse_packet_mutations(std::string_view text);

std::expected<PacketMutationBatch, std::string> load_packet_mutations(const std::filesystem::path& path);
std::expected<void, std::string> save_packet_mutations(const std::filesystem::path& path, const PacketMutationBatch& batch);

std::expected<std::string, std::string> packet_mutation_script(const PacketMutationBatch& batch);
std::expected<void, std::string> save_packet_mutation_script(const std::filesystem::path& path, const PacketMutationBatch& batch);

}
