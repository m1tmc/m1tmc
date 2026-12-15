// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketTestRun.hpp"

#include <filesystem>
#include <variant>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_TEST_RUN_EVIDENCE_BYTES = 4 * 1024 * 1024;
inline constexpr std::size_t MAXIMUM_TEST_RUN_SETTINGS_BYTES = 64 * 1024;

struct PacketTestRunSettings {
    PacketVariationSettings recipe;
    PacketTestRunOptions options;
};

using SavedPacketInvestigation = std::variant<PacketTestRunSnapshot, PacketTestRunSettings, PacketVariantBatch>;
std::expected<SavedPacketInvestigation, std::string> load_packet_investigation(const std::filesystem::path& path);

std::expected<std::string, std::string> serialize_packet_test_run_settings(const PacketTestRunSettings& settings);
std::expected<PacketTestRunSettings, std::string> parse_packet_test_run_settings(std::string_view text);
std::expected<PacketTestRunSettings, std::string> load_packet_test_run_settings(const std::filesystem::path& path);
std::expected<void, std::string> save_packet_test_run_settings(const std::filesystem::path& path, const PacketTestRunSettings& settings);

std::expected<std::string, std::string> serialize_packet_test_run_evidence(const PacketTestRunSnapshot& test_run);
std::expected<void, std::string> save_packet_test_run_evidence(const std::filesystem::path& path, const PacketTestRunSnapshot& test_run);
std::expected<PacketTestRunSnapshot, std::string> parse_packet_test_run_evidence(std::string_view text);
std::expected<PacketTestRunSnapshot, std::string> load_packet_test_run_evidence(const std::filesystem::path& path);

std::string describe_packet_test_run(const PacketTestRunSnapshot& test_run, std::optional<std::size_t> case_index = {});
std::string describe_packet_test_run_comparison(const PacketTestRunSnapshot& before, const PacketTestRunSnapshot& after);

}
