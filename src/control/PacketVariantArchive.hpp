// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketVariation.hpp"

#include <filesystem>

namespace m1tmc {

std::expected<std::string, std::string> serialize_packet_variants(const PacketVariantBatch& batch);
std::expected<PacketVariantBatch, std::string> parse_packet_variants(std::string_view text);

std::expected<PacketVariantBatch, std::string> load_packet_variants(const std::filesystem::path& path);
std::expected<void, std::string> save_packet_variants(const std::filesystem::path& path, const PacketVariantBatch& batch);

std::expected<std::string, std::string> packet_variant_script(const PacketVariantBatch& batch);
std::expected<void, std::string> save_packet_variant_script(const std::filesystem::path& path, const PacketVariantBatch& batch);

}
