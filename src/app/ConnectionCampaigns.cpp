// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"

#include <algorithm>

namespace m1tmc {

std::expected<std::uint64_t, std::string> ConnectionService::start_campaign(const SessionSnapshot& binding, const PacketMutationBatch& batch,
    const PacketCampaignOptions& options, ExecutionPermission permission) {
    if (!proxy || !campaign || !permission || !permission->load()) {
        return std::unexpected("Campaign requires an active proxy and explicit execution approval.");
    }
    const auto sessions = session_snapshots();
    const auto current = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.number == binding.number && !binding.identity.empty() && item.identity == binding.identity &&
            item.protocol_generation == binding.protocol_generation && item.protocol == binding.protocol && item.state == binding.state;
    });
    if (current == sessions.end()) {
        return std::unexpected("The approved campaign connection or protocol generation is no longer current.");
    }
    return accept_campaign(binding.number, batch, options, std::move(permission), false);
}

std::expected<std::uint64_t, std::string> ConnectionService::accept_campaign(std::uint64_t session, const PacketMutationBatch& batch,
    const PacketCampaignOptions& options, ExecutionPermission permission, bool replay_source) {
    if (!campaign) {
        return std::unexpected("Start the proxy before running a campaign.");
    }
    if (script_snapshot().active()) {
        return std::unexpected("Stop the active Script or Workflow run before starting a campaign.");
    }
    const auto started = campaign->start(session, batch, options, std::move(permission));
    if (!started) {
        return std::unexpected(started.error());
    }
    campaign_replay_source = replay_source;
    return campaign->snapshot().run_id;
}

std::string ConnectionService::stop_campaign(std::uint64_t run_id) {
    if (!campaign || !run_id || campaign->snapshot().run_id != run_id) {
        return "The requested campaign is no longer active.";
    }
    return campaign->stop();
}

PacketCampaignSnapshot ConnectionService::campaign_snapshot() const {
    return campaign ? campaign->snapshot() : retained_campaign;
}

}
