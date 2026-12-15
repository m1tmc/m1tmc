// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiLayout.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketTestRun.hpp"

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

string tui_test_run_case_label(PacketTestRunCaseStatus status) {
    switch (status) {
        case PacketTestRunCaseStatus::Pending:
            return community_messages().text("tui.experimentstyle.not_attempted");
        case PacketTestRunCaseStatus::Queued:
            return community_messages().text("tui.experimentstyle.queued");
        case PacketTestRunCaseStatus::Written:
            return community_messages().text("tui.experimentstyle.socket_written");
        case PacketTestRunCaseStatus::Skipped:
            return community_messages().text("tui.experimentstyle.skipped");
        case PacketTestRunCaseStatus::Failed:
            return community_messages().text("tui.experimentstyle.failed");
        case PacketTestRunCaseStatus::Cancelled:
            return community_messages().text("tui.experimentstyle.cancelled");
        case PacketTestRunCaseStatus::Unconfirmed:
            return community_messages().text("tui.experimentstyle.write_unconfirmed");
    }

    return community_messages().text("tui.experimentstyle.unavailable");
}

TuiTone tui_test_run_case_tone(PacketTestRunCaseStatus status) {
    switch (status) {
        case PacketTestRunCaseStatus::Failed:
            return TuiTone::Error;
        case PacketTestRunCaseStatus::Queued:
        case PacketTestRunCaseStatus::Unconfirmed:
            return TuiTone::Modified;
        case PacketTestRunCaseStatus::Written:
            return TuiTone::Field;
        default:
            return TuiTone::Muted;
    }
}

vector<string> tui_test_run_summary(const PacketTestRunSnapshot& test_run) {
    size_t pending = 0;
    size_t queued = 0;
    size_t written = 0;
    size_t skipped = 0;
    size_t failed = 0;
    size_t cancelled = 0;
    size_t unconfirmed = 0;

    for (const auto& item : test_run.cases) {
        switch (item.status) {
            case PacketTestRunCaseStatus::Pending:
                ++pending;
                break;
            case PacketTestRunCaseStatus::Queued:
                ++queued;
                break;
            case PacketTestRunCaseStatus::Written:
                ++written;
                break;
            case PacketTestRunCaseStatus::Skipped:
                ++skipped;
                break;
            case PacketTestRunCaseStatus::Failed:
                ++failed;
                break;
            case PacketTestRunCaseStatus::Cancelled:
                ++cancelled;
                break;
            case PacketTestRunCaseStatus::Unconfirmed:
                ++unconfirmed;
                break;
        }
    }

    return {
        community_messages().text("tui.experimentstyle.selected_not_attempted_skipped_cancelled", {{"experiment_cases_count", to_string(test_run.cases.size())}, {"pending", to_string(pending)}, {"skipped", to_string(skipped)}, {"cancelled", to_string(cancelled)}}),
        community_messages().text("tui.experimentstyle.socket_writes_queued_unconfirmed_failed", {{"written", to_string(written)}, {"queued", to_string(queued)}, {"unconfirmed", to_string(unconfirmed)}, {"failed", to_string(failed)}})
    };
}

string tui_observation_summary(const PacketTestRunResponses& observations) {
    if (observations.status == PacketTestRunWindowStatus::NotStarted) {
        return community_messages().text("tui.experimentstyle.observation_not_started");
    }

    if (observations.status == PacketTestRunWindowStatus::Disabled) {
        return community_messages().text("tui.experimentstyle.observation_off");
    }

    string result = community_messages().text("tui.experimentstyle.observation_window", {{"observations_status", string(packet_test_run_window_name(observations.status))}});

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

string tui_test_run_case_summary(const PacketTestRunCase& item) {
    string result = community_messages().text("tui.experimentstyle.case", {{"item_index", to_string(item.index)}, {"item_status", string(tui_test_run_case_label(item.status))}});

    if (!item.error.empty()) {
        result += community_messages().text("tui.experimentstyle.summary", {{"item_error", item.error}});
    }

    if (item.status == PacketTestRunCaseStatus::Written) {
        result += community_messages().text("tui.experimentstyle.minecraft_acceptance_unverified");
    }

    return result + tui_observation_summary(item.responses);
}

}
