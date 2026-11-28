// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketCampaignAnalysis.hpp"
#include "control/ExecutionPermission.hpp"
#include "control/PacketMutation.hpp"
#include "control/SessionSnapshot.hpp"
#include "events/PlayPacketEvent.hpp"

#include <boost/asio/io_context.hpp>

#include <functional>
#include <memory>

namespace m1tmc {

inline constexpr std::uint64_t DEFAULT_CAMPAIGN_DELAY_MS = 250;
inline constexpr std::uint64_t MAXIMUM_CAMPAIGN_DELAY_MS = 10'000;
inline constexpr std::uint64_t MAXIMUM_CAMPAIGN_PACING_MS = 60'000;
inline constexpr std::uint64_t DEFAULT_CAMPAIGN_WRITE_TIMEOUT_MS = 5'000;
inline constexpr std::uint64_t MAXIMUM_CAMPAIGN_WRITE_TIMEOUT_MS = 30'000;
inline constexpr std::uint64_t DEFAULT_CAMPAIGN_RESPONSE_MS = 500;
inline constexpr std::uint64_t MAXIMUM_CAMPAIGN_RESPONSE_MS = 10'000;
inline constexpr std::size_t MAXIMUM_CAMPAIGN_INPUT_CHARACTERS = 128;

struct PacketCampaignOptions {
    std::size_t first_case = 1;
    std::size_t last_case = 1;
    std::uint64_t delay_ms = DEFAULT_CAMPAIGN_DELAY_MS;
    std::uint64_t write_timeout_ms = DEFAULT_CAMPAIGN_WRITE_TIMEOUT_MS;
    std::uint64_t response_ms = 0;
};

enum class PacketCampaignStatus {
    Idle,
    Running,
    Stopping,
    Completed,
    Stopped,
    Failed
};
enum class PacketCampaignCaseStatus {
    Pending,
    Queued,
    Written,
    Skipped,
    Failed,
    Cancelled,
    Unconfirmed
};

struct PacketCampaignCase {
    std::size_t index;
    PacketCampaignCaseStatus status = PacketCampaignCaseStatus::Pending;
    std::optional<std::uint64_t> send_sequence;
    std::string error;
    std::optional<MinecraftPacket> packet = {};
    std::int64_t written_timestamp_unix_us = 0;
    PacketCampaignResponses responses{};
};

struct PacketCampaignSnapshot {
    std::uint64_t run_id = 0;
    std::uint64_t session = 0;
    std::string capture_session_id;
    std::string batch_id;
    PacketContext context{};
    std::uint64_t source_sequence = 0;
    PacketCampaignOptions options;
    PacketCampaignStatus status = PacketCampaignStatus::Idle;
    std::vector<PacketCampaignCase> cases;
    std::string message;
    bool session_closed = false;
    std::int64_t session_closed_timestamp_unix_us = 0;
};

std::expected<PacketCampaignOptions, std::string> parse_packet_campaign_options(std::string_view text);
std::expected<void, std::string> validate_packet_campaign_options(const PacketCampaignOptions& options);
std::string_view packet_campaign_status_name(PacketCampaignStatus status);
std::string_view packet_campaign_case_status_name(PacketCampaignCaseStatus status);

class PacketCampaignRunner {
public:
    using Send = std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const MinecraftPacket&, PacketDirection, std::uint64_t)>;
    using SessionReader = std::function<std::optional<SessionSnapshot>(std::uint64_t)>;

    PacketCampaignRunner(boost::asio::io_context& context, Send send, SessionReader sessions);
    ~PacketCampaignRunner();

    PacketCampaignRunner(const PacketCampaignRunner&) = delete;
    PacketCampaignRunner& operator=(const PacketCampaignRunner&) = delete;

    std::expected<void, std::string> start(std::uint64_t session, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission = {});
    std::string stop();
    PacketCampaignSnapshot snapshot() const;

    std::function<void(std::uint64_t, const PlayPacketEvent&)> observer();
    std::function<void(std::uint64_t)> closed_observer();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
