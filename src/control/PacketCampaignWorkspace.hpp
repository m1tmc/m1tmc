// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketCampaign.hpp"

#include <filesystem>
#include <variant>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_CAMPAIGN_EVIDENCE_BYTES = 4 * 1024 * 1024;
inline constexpr std::size_t MAXIMUM_CAMPAIGN_SETTINGS_BYTES = 64 * 1024;

struct PacketCampaignSettings {
    PacketMutationRecipe recipe;
    PacketCampaignOptions options;
};

using SavedPacketInvestigation = std::variant<PacketCampaignSnapshot, PacketCampaignSettings, PacketMutationBatch>;
std::expected<SavedPacketInvestigation, std::string> load_packet_investigation(const std::filesystem::path& path);

std::expected<std::string, std::string> serialize_packet_campaign_settings(const PacketCampaignSettings& settings);
std::expected<PacketCampaignSettings, std::string> parse_packet_campaign_settings(std::string_view text);
std::expected<PacketCampaignSettings, std::string> load_packet_campaign_settings(const std::filesystem::path& path);
std::expected<void, std::string> save_packet_campaign_settings(const std::filesystem::path& path, const PacketCampaignSettings& settings);

std::expected<std::string, std::string> serialize_packet_campaign_evidence(const PacketCampaignSnapshot& campaign);
std::expected<void, std::string> save_packet_campaign_evidence(const std::filesystem::path& path, const PacketCampaignSnapshot& campaign);
std::expected<PacketCampaignSnapshot, std::string> parse_packet_campaign_evidence(std::string_view text);
std::expected<PacketCampaignSnapshot, std::string> load_packet_campaign_evidence(const std::filesystem::path& path);

std::string describe_packet_campaign(const PacketCampaignSnapshot& campaign, std::optional<std::size_t> case_index = {});
std::string describe_packet_campaign_comparison(const PacketCampaignSnapshot& before, const PacketCampaignSnapshot& after);

}
