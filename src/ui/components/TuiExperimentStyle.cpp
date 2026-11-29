// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "control/PacketCampaign.hpp"

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

string_view tui_campaign_case_label(PacketCampaignCaseStatus status) {
    switch (status) {
        case PacketCampaignCaseStatus::Pending:
            return "Not attempted";
        case PacketCampaignCaseStatus::Queued:
            return "Queued";
        case PacketCampaignCaseStatus::Written:
            return "Socket written";
        case PacketCampaignCaseStatus::Skipped:
            return "Skipped";
        case PacketCampaignCaseStatus::Failed:
            return "Failed";
        case PacketCampaignCaseStatus::Cancelled:
            return "Cancelled";
        case PacketCampaignCaseStatus::Unconfirmed:
            return "Write unconfirmed";
    }

    return "Unavailable";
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
        "Selected: " + to_string(experiment.cases.size()) + " | not attempted: " + to_string(pending) +
                " | skipped: " + to_string(skipped) + " | cancelled: " + to_string(cancelled),
        "Socket writes: " + to_string(written) + " | queued: " + to_string(queued) + " | unconfirmed: " + to_string(unconfirmed) +
            " | failed: " + to_string(failed)
    };
}

string tui_observation_summary(const PacketCampaignResponses& observations) {
    if (observations.status == PacketCampaignWindowStatus::NotStarted) {
        return "Observation: not started.";
    }

    if (observations.status == PacketCampaignWindowStatus::Disabled) {
        return "Observation: off.";
    }

    string result = "Observation window: " + string(packet_campaign_window_name(observations.status)) + "\n";

    if (!observations.observed_packets) {
        result += "No subsequent packets observed.\n";
    } else {
        result += "Subsequent packets: " + to_string(observations.observed_packets) + " | retained: " + to_string(observations.packets.size()) + "\n";

        if (observations.player_corrections) {
            result += "Player corrections: " + to_string(observations.player_corrections) + "\n";
        }

        if (observations.inventory_updates) {
            result += "Inventory updates: " + to_string(observations.inventory_updates) + "\n";
        }

        if (observations.disconnect_packets) {
            result += "Disconnect packets: " + to_string(observations.disconnect_packets) + "\n";
        }

        const auto classified = observations.player_corrections + observations.inventory_updates + observations.disconnect_packets;

        if (observations.observed_packets > classified) {
            result += "Other traffic: " + to_string(observations.observed_packets - classified) + "\n";
        }
    }

    if (observations.session_closed) {
        result += "Connection closed during observation.\n";
    }

    result += "Observed traffic does not establish causation or Minecraft acceptance.";

    return result;
}

string tui_experiment_case_summary(const PacketCampaignCase& item) {
    string result = "Case " + to_string(item.index) + " | " + string(tui_campaign_case_label(item.status)) + "\n";

    if (!item.error.empty()) {
        result += item.error + "\n";
    }

    if (item.status == PacketCampaignCaseStatus::Written) {
        result += "Minecraft acceptance: unverified.\n";
    }

    return result + tui_observation_summary(item.responses);
}

}
