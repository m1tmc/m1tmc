// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketCampaign.hpp"

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

string tui_campaign_case_label(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Pending:
            return community_messages().text("tui.experimentstyle.not_attempted");
        case PacketCampaignCaseStatus::Queued:
            return community_messages().text("tui.experimentstyle.queued");
        case PacketCampaignCaseStatus::Written:
            return community_messages().text("tui.experimentstyle.socket_written");
        case PacketCampaignCaseStatus::Skipped:
            return community_messages().text("tui.experimentstyle.skipped");
        case PacketCampaignCaseStatus::Failed:
            return community_messages().text("tui.experimentstyle.failed");
        case PacketCampaignCaseStatus::Cancelled:
            return community_messages().text("tui.experimentstyle.cancelled");
        case PacketCampaignCaseStatus::Unconfirmed:
            return community_messages().text("tui.experimentstyle.write_unconfirmed");
    }

    return community_messages().text("tui.experimentstyle.unavailable");
}

TuiTone tui_campaign_case_tone(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Failed:
            return TuiTone::Error;
        case PacketCampaignCaseStatus::Queued:
        case PacketCampaignCaseStatus::Unconfirmed:
            return TuiTone::Modified;
        case PacketCampaignCaseStatus::Written:
            return TuiTone::Field;
        default:
            return TuiTone::Muted;
    }
}

vector<string> tui_experiment_summary(const PacketCampaignSnapshot& experiment) {
    size_t pending = 0;
    size_t queued = 0;
    size_t written = 0;
    size_t skipped = 0;
    size_t failed = 0;
    size_t cancelled = 0;
    size_t unconfirmed = 0;

    for (const auto& item : experiment.cases) {
        switch (item.status) {
            case PacketCampaignCaseStatus::Pending:
                ++pending;
                break;
            case PacketCampaignCaseStatus::Queued:
                ++queued;
                break;
            case PacketCampaignCaseStatus::Written:
                ++written;
                break;
            case PacketCampaignCaseStatus::Skipped:
                ++skipped;
                break;
            case PacketCampaignCaseStatus::Failed:
                ++failed;
                break;
            case PacketCampaignCaseStatus::Cancelled:
                ++cancelled;
                break;
            case PacketCampaignCaseStatus::Unconfirmed:
                ++unconfirmed;
                break;
        }
    }

    return {
        community_messages().text("tui.experimentstyle.selected_not_attempted_skipped_cancelled", {{"experiment_cases_count", to_string(experiment.cases.size())}, {"pending", to_string(pending)}, {"skipped", to_string(skipped)}, {"cancelled", to_string(cancelled)}}),
        community_messages().text("tui.experimentstyle.socket_writes_queued_unconfirmed_failed", {{"written", to_string(written)}, {"queued", to_string(queued)}, {"unconfirmed", to_string(unconfirmed)}, {"failed", to_string(failed)}})
    };
}

string tui_observation_summary(const PacketCampaignResponses& observations) {
    if (observations.status == PacketCampaignWindowStatus::NotStarted) {
        return community_messages().text("tui.experimentstyle.observation_not_started");
    }

    if (observations.status == PacketCampaignWindowStatus::Disabled) {
        return community_messages().text("tui.experimentstyle.observation_off");
    }

    string result = community_messages().text("tui.experimentstyle.observation_window", {{"observations_status", string(packet_campaign_window_name(observations.status))}});

    if (!observations.observed_packets) {
        result += community_messages().text("tui.experimentstyle.no_subsequent_packets_observed");
    } else {
        result += community_messages().text("tui.experimentstyle.subsequent_packets_retained", {{"observations_packets_count", to_string(observations.packets.size())}}, observations.observed_packets);

        if (observations.player_corrections) {
            result += community_messages().text("tui.experimentstyle.player_corrections", {{"observations_player_corrections", to_string(observations.player_corrections)}});
        }

        if (observations.inventory_updates) {
            result += community_messages().text("tui.experimentstyle.inventory_updates", {{"observations_inventory_updates", to_string(observations.inventory_updates)}});
        }

        if (observations.disconnect_packets) {
            result += community_messages().text("tui.experimentstyle.disconnect_packets", {{"observations_disconnect_packets", to_string(observations.disconnect_packets)}});
        }

        const auto classified = observations.player_corrections + observations.inventory_updates + observations.disconnect_packets;

        if (observations.observed_packets > classified) {
            result += community_messages().text("tui.experimentstyle.other_traffic", {{"observed_packets_classified", to_string(observations.observed_packets - classified)}});
        }
    }

    if (observations.session_closed) {
        result += community_messages().text("tui.experimentstyle.connection_closed_during_observation");
    }

    result += community_messages().text("tui.experimentstyle.observed_traffic_does_not_establish_causation_or_minecraft_acceptance");

    return result;
}

string tui_experiment_case_summary(const PacketCampaignCase& item) {
    string result = community_messages().text("tui.experimentstyle.case", {{"item_index", to_string(item.index)}, {"item_status", string(tui_campaign_case_label(item.status))}});

    if (!item.error.empty()) {
        result += community_messages().text("tui.experimentstyle.summary", {{"item_error", item.error}});
    }

    if (item.status == PacketCampaignCaseStatus::Written) {
        result += community_messages().text("tui.experimentstyle.minecraft_acceptance_unverified");
    }

    return result + tui_observation_summary(item.responses);
}

}
