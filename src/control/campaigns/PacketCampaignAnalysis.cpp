// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaignAnalysis.hpp"

#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace m1tmc {

using std::array;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

PacketCampaignResponseKind packet_campaign_response_kind(const MinecraftPacket& packet, const PacketContext& context) {
    const string name = packet_name(packet, context);

    if (name == "kick_disconnect") {
        return PacketCampaignResponseKind::Disconnect;
    }

    if (name == "position" || name == "player_rotation") {
        return PacketCampaignResponseKind::PlayerCorrection;
    }

    static constexpr array<string_view, 5> inventory_names{
        "window_items",
        "set_slot",
        "set_cursor_item",
        "set_player_inventory",
        "held_item_slot"
    };

    for (string_view inventory : inventory_names) {
        if (name == inventory) {
            return PacketCampaignResponseKind::InventoryUpdate;
        }
    }

    return PacketCampaignResponseKind::Other;
}

string_view packet_campaign_window_name(PacketCampaignWindowStatus status) {
    switch (status) {
        case PacketCampaignWindowStatus::NotStarted:
            return "not_started";
        case PacketCampaignWindowStatus::Disabled:
            return "disabled";
        case PacketCampaignWindowStatus::Open:
            return "observing";
        case PacketCampaignWindowStatus::Completed:
            return "completed";
        case PacketCampaignWindowStatus::Interrupted:
            return "interrupted";
    }

    return "invalid";
}

string_view packet_campaign_response_name(PacketCampaignResponseKind kind) {
    switch (kind) {
        case PacketCampaignResponseKind::Other:
            return "other";
        case PacketCampaignResponseKind::PlayerCorrection:
            return "player_correction";
        case PacketCampaignResponseKind::InventoryUpdate:
            return "inventory_update";
        case PacketCampaignResponseKind::Disconnect:
            return "disconnect";
    }

    return "invalid";
}

void record_campaign_response(PacketCampaignResponses& responses, const PlayPacketEvent& event, uint64_t after_write_us) {
    const auto& original = event.original;

    if (responses.status != PacketCampaignWindowStatus::Open ||
        event.injected ||
        event.delivery ||
        event.interception ||
        original.context.direction != PacketDirection::ServerToClient ||
        original.context.state != ProtocolState::Play ||
        !is_supported_interception_protocol(original.context.protocol_version)) {
        return;
    }

    const MinecraftPacket packet{original.identifier, {}};
    const auto kind = packet_campaign_response_kind(packet, original.context);

    ++responses.observed_packets;

    if (kind == PacketCampaignResponseKind::PlayerCorrection) {
        ++responses.player_corrections;
    } else if (kind == PacketCampaignResponseKind::InventoryUpdate) {
        ++responses.inventory_updates;
    } else if (kind == PacketCampaignResponseKind::Disconnect) {
        ++responses.disconnect_packets;
    }

    if (responses.packets.size() >= MAXIMUM_CAMPAIGN_RESPONSES) {
        ++responses.omitted_packets;
        return;
    }

    const size_t available = responses.retained_bytes < MAXIMUM_CAMPAIGN_RESPONSE_BYTES ? MAXIMUM_CAMPAIGN_RESPONSE_BYTES - responses.retained_bytes : 0;
    const size_t retained = min({original.payload.size(), MAXIMUM_CAMPAIGN_RESPONSE_PAYLOAD, available});

    PacketCampaignResponse response{
        event.sequence,
        event.timestamp_unix_us,
        after_write_us,
        original.context,
        {original.identifier, {original.payload.begin(), original.payload.begin() + retained}},
        original.payload.size(),
        retained != original.payload.size(),
        event.decode_error.has_value(),
        kind
    };

    responses.retained_bytes += retained;
    responses.packets.push_back(move(response));
}

string describe_campaign_responses(const PacketCampaignResponses& responses) {
    string text = community_messages().text("cli.campaign.window", {{"status", string(packet_campaign_window_name(responses.status))}});

    if (responses.status == PacketCampaignWindowStatus::Completed && responses.observed_packets == 0) {
        text += community_messages().text("cli.campaign.quiet");
    }

    text += community_messages().text("cli.campaign.observed", {
        {"observed_packets", to_string(responses.observed_packets)},
        {"omitted_packets", to_string(responses.omitted_packets)},
        {"player_corrections", to_string(responses.player_corrections)},
        {"inventory_updates", to_string(responses.inventory_updates)},
        {"disconnect_packets", to_string(responses.disconnect_packets)}
    });

    if (responses.session_closed) {
        text += community_messages().text("cli.campaign.session_closed");
    }

    text += community_messages().text("cli.campaign.observations");

    for (const auto& packet : responses.packets) {
        text += community_messages().text("cli.campaign.response", {
            {"sequence", to_string(packet.sequence)},
            {"after_write_us", to_string(packet.after_write_us)},
            {"name", packet_name(packet.packet, packet.context)},
            {"kind", string(packet_campaign_response_name(packet.kind))}
        });
    }

    return text;
}

string describe_campaign_response(const PacketCampaignResponse& response) {
    string text = community_messages().text("cli.campaign.response_packet", {
        {"sequence", to_string(response.sequence)},
        {"name", packet_name(response.packet, response.context)},
        {"kind", string(packet_campaign_response_name(response.kind))},
        {"after_write_us", to_string(response.after_write_us)},
        {"payload_size", to_string(response.payload_size)},
        {"bytes", to_string(response.packet.payload.size())}
    });

    if (response.payload_truncated) {
        text += community_messages().text("cli.campaign.prefix", {{"bytes", encode_packet_hex(response.packet.payload)}});
    } else {
        text += describe_packet(response.packet, response.context);
    }

    if (response.validation_failed) {
        text += community_messages().text("cli.campaign.validation");
    }

    return text;
}

}
