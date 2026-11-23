// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <expected>
#include <filesystem>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_CAMPAIGN_RESPONSES = 32;
inline constexpr std::size_t MAXIMUM_CAMPAIGN_RESPONSE_PAYLOAD = 4096;
inline constexpr std::size_t MAXIMUM_CAMPAIGN_RESPONSE_BYTES = 16 * 1024;
inline constexpr std::size_t MAXIMUM_CAMPAIGN_EVIDENCE_BYTES = 4 * 1024 * 1024;

enum class PacketCampaignWindowStatus { NotStarted, Disabled, Open, Completed, Interrupted };
enum class PacketCampaignResponseKind { Other, PlayerCorrection, InventoryUpdate, Disconnect };

struct PacketCampaignResponse {
    std::uint64_t sequence;
    std::int64_t timestamp_unix_us;
    std::uint64_t after_write_us;
    PacketContext context;
    MinecraftPacket packet;
    std::size_t payload_size;
    bool payload_truncated;
    bool validation_failed;
    PacketCampaignResponseKind kind;
};

struct PacketCampaignResponses {
    PacketCampaignWindowStatus status = PacketCampaignWindowStatus::NotStarted;
    std::uint64_t elapsed_us = 0;
    std::uint64_t observed_packets = 0;
    std::uint64_t omitted_packets = 0;
    std::uint64_t player_corrections = 0;
    std::uint64_t inventory_updates = 0;
    std::uint64_t disconnect_packets = 0;
    std::size_t retained_bytes = 0;
    bool session_closed = false;
    std::vector<PacketCampaignResponse> packets;
};

struct PacketCampaignSnapshot;

std::string_view packet_campaign_window_name(PacketCampaignWindowStatus status);
std::string_view packet_campaign_response_name(PacketCampaignResponseKind kind);
PacketCampaignResponseKind packet_campaign_response_kind(const MinecraftPacket& packet, const PacketContext& context);
void record_campaign_response(PacketCampaignResponses& responses, const PlayPacketEvent& event, std::uint64_t after_write_us);
std::string describe_campaign_responses(const PacketCampaignResponses& responses);
std::string describe_campaign_response(const PacketCampaignResponse& response);
std::expected<std::string, std::string> serialize_packet_campaign_evidence(const PacketCampaignSnapshot& campaign);
std::expected<void, std::string> save_packet_campaign_evidence(const std::filesystem::path& path, const PacketCampaignSnapshot& campaign);

}
