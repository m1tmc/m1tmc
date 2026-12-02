// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaignWorkspace.hpp"

#include "control/PacketInspection.hpp"
#include "ui/localization/Localization.hpp"

#include <algorithm>

namespace m1tmc {

using std::optional;
using std::size_t;
using std::string;
using std::to_string;

namespace {

string options_text(const PacketCampaignOptions& options) {
    return community_messages().text("cli.campaign.options", {
        {"first_case", to_string(options.first_case)},
        {"last_case", to_string(options.last_case)},
        {"delay_ms", to_string(options.delay_ms)},
        {"response_ms", to_string(options.response_ms)},
        {"write_timeout_ms", to_string(options.write_timeout_ms)}
    });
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
    string text = community_messages().text("cli.campaign.saved", {
        {"run_id", to_string(campaign.run_id)},
        {"status", string(packet_campaign_status_name(campaign.status))},
        {"session", to_string(campaign.session)},
        {"capture_session_id", (campaign.capture_session_id.empty() ? community_messages().text("cli.campaign.unknown") : campaign.capture_session_id)},
        {"batch_id", campaign.batch_id},
        {"source_sequence", to_string(campaign.source_sequence)},
        {"options", options_text(campaign.options)}
    });

    if (campaign.session_closed) {
        text += community_messages().text("cli.campaign.closed");
    }

    for (const auto& item : campaign.cases) {
        if (case_index && *case_index != item.index) {
            continue;
        }

        text += community_messages().text("cli.campaign.case", {
            {"index", to_string(item.index)},
            {"status", packet_campaign_case_status_name(item.status)}
        }) +
            (item.send_sequence ? community_messages().text("cli.campaign.send", {{"sequence", to_string(*item.send_sequence)}}) : "") + (item.error.empty() ? "" : item.error + "\n") +
            describe_campaign_responses(item.responses);

        if (case_index && item.packet) {
            text += community_messages().text("cli.campaign.candidate") + describe_packet(*item.packet, campaign.context);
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

    string text = community_messages().text("cli.campaign.comparison", {
        {"before", to_string(before.run_id)},
        {"after", to_string(after.run_id)}
    });
    text += same_context ? community_messages().text("cli.campaign.context_matches") : community_messages().text("cli.campaign.context_differs");
    text += same_timing ? community_messages().text("cli.campaign.timing_matches") : community_messages().text("cli.campaign.timing_differs");
    text += community_messages().text("cli.campaign.comparison_sources", {
        {"before_options", options_text(before.options)},
        {"after_options", options_text(after.options)},
        {"before_session", to_string(before.session)},
        {"before_capture", before.capture_session_id.empty() ? community_messages().text("cli.campaign.unknown") : before.capture_session_id},
        {"before_sequence", to_string(before.source_sequence)},
        {"after_session", to_string(after.session)},
        {"after_capture", after.capture_session_id.empty() ? community_messages().text("cli.campaign.unknown") : after.capture_session_id},
        {"after_sequence", to_string(after.source_sequence)},
        {"before_status", packet_campaign_status_name(before.status)},
        {"after_status", packet_campaign_status_name(after.status)},
        {"before_closed", before.session_closed ? community_messages().text("cli.campaign.yes") : community_messages().text("cli.campaign.no")},
        {"after_closed", after.session_closed ? community_messages().text("cli.campaign.yes") : community_messages().text("cli.campaign.no")}
    });

    if (before.batch_id != after.batch_id) {
        text += community_messages().text("cli.campaign.batches");
    }

    for (size_t index = 1; index <= MAXIMUM_MUTATION_CASES; ++index) {
        const auto left = find_case(before, index);
        const auto right = find_case(after, index);

        if (!left && !right) {
            continue;
        }

        text += community_messages().text("cli.campaign.case_index", {{"index", to_string(index)}});

        if (!left || !right) {
            text += left ? community_messages().text("cli.campaign.only_before") : community_messages().text("cli.campaign.only_after");
            continue;
        }

        const bool same_candidate = same_context &&
            left->packet &&
            right->packet &&
            left->packet->identifier == right->packet->identifier &&
            left->packet->payload == right->packet->payload;

        text += same_candidate ? community_messages().text("cli.campaign.candidate_matches") : community_messages().text("cli.campaign.candidate_differs");
        text += community_messages().text("cli.campaign.write_status", {
            {"before_status", string(packet_campaign_case_status_name(left->status))},
            {"after_status", string(packet_campaign_case_status_name(right->status))}
        });

        if (!left->error.empty() || !right->error.empty()) {
            text += community_messages().text("cli.campaign.write_errors", {
                {"before_error", left->error},
                {"after_error", right->error}
            });
        }

        text += community_messages().text("cli.campaign.responses", {
            {"before_responses", describe_campaign_responses(left->responses)},
            {"after_responses", describe_campaign_responses(right->responses)}
        });

        const auto& left_packets = left->responses.packets;
        const auto& right_packets = right->responses.packets;

        for (size_t position = 0; position < std::max(left_packets.size(), right_packets.size()); ++position) {
            if (position >= left_packets.size() || position >= right_packets.size()) {
                text += position < left_packets.size()
                    ? community_messages().text("cli.campaign.response_only_before", {{"position", to_string(position + 1)}})
                    : community_messages().text("cli.campaign.response_only_after", {{"position", to_string(position + 1)}});
                continue;
            }

            const auto& left_packet = left_packets[position];
            const auto& right_packet = right_packets[position];

            const bool same_packet = left_packet.packet.identifier == right_packet.packet.identifier &&
                left_packet.context.protocol_version == right_packet.context.protocol_version &&
                left_packet.packet.payload == right_packet.packet.payload;

            if (left_packet.payload_truncated || right_packet.payload_truncated) {
                text += same_packet
                    ? community_messages().text("cli.campaign.response_prefix_match", {{"position", to_string(position + 1)}})
                    : community_messages().text("cli.campaign.response_prefix_differs", {{"position", to_string(position + 1)}});
            } else {
                text += same_packet
                    ? community_messages().text("cli.campaign.response_match", {{"position", to_string(position + 1)}})
                    : community_messages().text("cli.campaign.response_differs", {{"position", to_string(position + 1)}});
            }

            text += community_messages().text("cli.campaign.payload_sizes", {
                {"before_bytes", to_string(left_packet.payload_size)},
                {"after_bytes", to_string(right_packet.payload_size)}
            });
        }
    }

    text += community_messages().text("cli.campaign.limits");

    return text;
}

}
