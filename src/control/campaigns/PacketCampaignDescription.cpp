// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaignWorkspace.hpp"

#include "control/PacketInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::optional;
using std::size_t;
using std::string;
using std::to_string;

namespace {

string options_text(const PacketCampaignOptions& options) {
    return to_string(options.first_case) + ".." + to_string(options.last_case) + " | delay " + to_string(options.delay_ms) + " ms | response " +
        to_string(options.response_ms) + " ms | write timeout " + to_string(options.write_timeout_ms) + " ms";
}

const PacketCampaignCase* find_case(const PacketCampaignSnapshot& campaign, size_t index) {
    for (const auto& item : campaign.cases) {
        if (item.index == index) {
            return &item;
        }
    }

    return nullptr;
}

}

string describe_packet_campaign(const PacketCampaignSnapshot& campaign, optional<size_t> case_index) {
    string text = "Saved campaign " + to_string(campaign.run_id) + " | " + string(packet_campaign_status_name(campaign.status)) + " at save time\n" +
        "Session " + to_string(campaign.session) + " | capture " + (campaign.capture_session_id.empty() ? "unknown" : campaign.capture_session_id) +
        " | batch " + campaign.batch_id + " | source #" + to_string(campaign.source_sequence) + "\n" + options_text(campaign.options) + "\n" +
        "Read-only evidence. Timing does not prove causation or Minecraft acceptance.\n";

    if (campaign.session_closed) {
        text += "Session closure recorded.\n";
    }

    for (const auto& item : campaign.cases) {
        if (case_index && *case_index != item.index) {
            continue;
        }

        text += "\nCase " + to_string(item.index) + " | " + string(packet_campaign_case_status_name(item.status)) + "\n" +
            (item.send_sequence ? "Send sequence #" + to_string(*item.send_sequence) + "\n" : "") + (item.error.empty() ? "" : item.error + "\n") +
            describe_campaign_responses(item.responses);

        if (case_index && item.packet) {
            text += "Candidate:\n" + describe_packet(*item.packet, campaign.context);
        }
    }

    return text;
}

string describe_packet_campaign_comparison(const PacketCampaignSnapshot& before, const PacketCampaignSnapshot& after) {
    const bool same_context = before.context.protocol_version == after.context.protocol_version &&
        before.context.state == after.context.state &&
        before.context.direction == after.context.direction;
    const bool same_timing = before.options.delay_ms == after.options.delay_ms &&
        before.options.response_ms == after.options.response_ms &&
        before.options.write_timeout_ms == after.options.write_timeout_ms;

    string text = "Campaign comparison | before " + to_string(before.run_id) + " | after " + to_string(after.run_id) +
        "\n"
        "Cases are aligned by index; candidate bytes and context are checked separately.\n" +
        string(same_context ? "Protocol context matches.\n" : "Protocol context differs; candidates are not equivalent.\n") +
        string(same_timing ? "Timing settings match.\n" : "Timing settings differ; observation counts cover different windows or pacing.\n") +
        "Before: " + options_text(before.options) + "\nAfter: " + options_text(after.options) + "\n" + "Before source: session " + to_string(before.session) +
        " | capture " + (before.capture_session_id.empty() ? "unknown" : before.capture_session_id) + " | source #" + to_string(before.source_sequence) + "\n" +
        "After source: session " + to_string(after.session) + " | capture " + (after.capture_session_id.empty() ? "unknown" : after.capture_session_id) +
        " | source #" + to_string(after.source_sequence) + "\n" + "Run status: " + string(packet_campaign_status_name(before.status)) + " -> " +
        string(packet_campaign_status_name(after.status)) + "\n" + "Session closed: " + string(before.session_closed ? "yes" : "no") + " -> " +
        string(after.session_closed ? "yes" : "no") + "\n" +
        "Each file keeps its own session, source and sequence numbers. A quiet window does not establish acceptance.\n";

    if (before.batch_id != after.batch_id) {
        text += "Batch identities differ; compare candidate bytes for each case.\n";
    }

    for (size_t index = 1; index <= MAXIMUM_MUTATION_CASES; ++index) {
        const auto left = find_case(before, index);
        const auto right = find_case(after, index);

        if (!left && !right) {
            continue;
        }

        text += "\nCase " + to_string(index) + "\n";

        if (!left || !right) {
            text += left ? "Only present before.\n" : "Only present after.\n";
            continue;
        }

        const bool same_candidate = same_context &&
            left->packet &&
            right->packet &&
            left->packet->identifier == right->packet->identifier &&
            left->packet->payload == right->packet->payload;

        text += same_candidate ? "Candidate bytes and context match.\n" : "Candidate differs or is unavailable; these are not equivalent inputs.\n";
        text += "Write status: " + string(packet_campaign_case_status_name(left->status)) + " -> " + string(packet_campaign_case_status_name(right->status)) + "\n";

        if (!left->error.empty() || !right->error.empty()) {
            text += "Before write message: " + left->error + "\nAfter write message: " + right->error + "\n";
        }

        text += "Before: " + describe_campaign_responses(left->responses) + "After: " + describe_campaign_responses(right->responses);

        const auto& left_packets = left->responses.packets;
        const auto& right_packets = right->responses.packets;

        for (size_t position = 0; position < std::max(left_packets.size(), right_packets.size()); ++position) {
            text += "Retained response " + to_string(position + 1) + " (arrival order only): ";

            if (position >= left_packets.size() || position >= right_packets.size()) {
                text += position < left_packets.size() ? "Only retained before.\n" : "Only retained after.\n";
                continue;
            }

            const auto& left_packet = left_packets[position];
            const auto& right_packet = right_packets[position];

            const bool same_packet = left_packet.packet.identifier == right_packet.packet.identifier &&
                left_packet.context.protocol_version == right_packet.context.protocol_version &&
                left_packet.packet.payload == right_packet.packet.payload;

            if (left_packet.payload_truncated || right_packet.payload_truncated) {
                text += same_packet ? "Retained prefixes match; complete payload comparison unavailable.\n"
                                    : "Retained prefixes differ; complete payload comparison unavailable.\n";
            } else {
                text += same_packet ? "Complete retained packets match.\n" : "Complete retained packets differ.\n";
            }

            text += "Original payload sizes: " + to_string(left_packet.payload_size) + " -> " + to_string(right_packet.payload_size) + " bytes\n";
        }
    }

    text += "\nDifferences describe retained observations, not causal effects or server acceptance.\n";

    return text;
}

}
