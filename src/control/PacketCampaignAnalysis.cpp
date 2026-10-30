// SPDX-License-Identifier: MPL-2.0

#include "control/PacketCampaignAnalysis.hpp"

#include "control/PacketCampaign.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::error_code;
using std::expected;
using std::ios;
using std::min;
using std::move;
using std::ofstream;
using std::size_t;
using std::streamsize;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;
using std::filesystem::remove;

namespace {

constexpr size_t MAXIMUM_EVIDENCE_PATH_CHARACTERS = 4096;
constexpr size_t MAXIMUM_EVIDENCE_ERROR_CHARACTERS = 512;
constexpr size_t MAXIMUM_BATCH_ID_CHARACTERS = 64;
constexpr size_t MAXIMUM_CAPTURE_SESSION_CHARACTERS = 256;
constexpr int CAMPAIGN_EVIDENCE_SCHEMA_VERSION = 1;

PacketCampaignResponseKind response_kind(const MinecraftPacket& packet, const PacketContext& context) {
    const string name = packet_name(packet, context);
    if (name == "kick_disconnect") {
        return PacketCampaignResponseKind::Disconnect;
    }
    if (name == "position" || name == "player_rotation") {
        return PacketCampaignResponseKind::PlayerCorrection;
    }
    static constexpr array<string_view, 5> inventory_names{"window_items", "set_slot", "set_cursor_item", "set_player_inventory", "held_item_slot"};
    for (string_view inventory : inventory_names) {
        if (name == inventory) {
            return PacketCampaignResponseKind::InventoryUpdate;
        }
    }
    return PacketCampaignResponseKind::Other;
}

json context_json(const PacketContext& context) {
    return {{"protocol", context.protocol_version}, {"state", "play"}, {"direction", context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"}};
}

json responses_json(const PacketCampaignResponses& responses) {
    json packets = json::array();
    for (const auto& response : responses.packets) {
        packets.push_back(
            {{"sequence", response.sequence}, {"timestamp_unix_us", response.timestamp_unix_us ? json(response.timestamp_unix_us) : json(nullptr)},
                {"after_write_us", response.after_write_us}, {"context", context_json(response.context)}, {"packet_id", response.packet.identifier},
                {"packet_name", packet_name(response.packet, response.context)}, {"kind", packet_campaign_response_name(response.kind)},
                {"payload_size", response.payload_size}, {"retained_payload_hex", encode_packet_hex(response.packet.payload)},
                {"payload_truncated", response.payload_truncated}, {"typed_decode_failed", response.validation_failed}});
    }
    return {{"window", packet_campaign_window_name(responses.status)}, {"elapsed_us", responses.elapsed_us}, {"observed_packets", responses.observed_packets},
        {"omitted_packets", responses.omitted_packets}, {"player_correction_packets", responses.player_corrections},
        {"inventory_update_packets", responses.inventory_updates}, {"disconnect_packets", responses.disconnect_packets},
        {"session_closed_in_window", responses.session_closed}, {"packets", move(packets)}};
}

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
    if (responses.status != PacketCampaignWindowStatus::Open || event.injected || event.delivery || event.interception ||
        original.context.direction != PacketDirection::ServerToClient || original.context.state != ProtocolState::Play ||
        !is_supported_interception_protocol(original.context.protocol_version)) {
        return;
    }
    const MinecraftPacket packet{original.identifier, {}};
    const auto kind = response_kind(packet, original.context);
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
    PacketCampaignResponse response{event.sequence, event.timestamp_unix_us, after_write_us, original.context,
        {original.identifier, {original.payload.begin(), original.payload.begin() + retained}}, original.payload.size(), retained != original.payload.size(),
        event.decode_error.has_value(), kind};
    responses.retained_bytes += retained;
    responses.packets.push_back(move(response));
}

string describe_campaign_responses(const PacketCampaignResponses& responses) {
    string text = "Response window: " + string(packet_campaign_window_name(responses.status)) + "\n";
    if (responses.status == PacketCampaignWindowStatus::Completed && responses.observed_packets == 0) {
        text += "No server packets observed in this window.\n";
    }
    text += "Observed " + to_string(responses.observed_packets) + " | omitted " + to_string(responses.omitted_packets) +
        "\n"
        "Player correction packets " +
        to_string(responses.player_corrections) + " | inventory packets " + to_string(responses.inventory_updates) + " | disconnect packets " +
        to_string(responses.disconnect_packets) + "\n";
    if (responses.session_closed) {
        text += "Session closed during this observation window.\n";
    }
    text += "Original server traffic observed after a confirmed write. Timing alone does not establish causation or acceptance.\n";
    for (const auto& packet : responses.packets) {
        text += "#" + to_string(packet.sequence) + " +" + to_string(packet.after_write_us) + " us " + packet_name(packet.packet, packet.context) + " | " +
            string(packet_campaign_response_name(packet.kind)) + "\n";
    }
    return text;
}

string describe_campaign_response(const PacketCampaignResponse& response) {
    string text = "Server packet #" + to_string(response.sequence) + " | " + packet_name(response.packet, response.context) + "\n" +
        string(packet_campaign_response_name(response.kind)) + " | +" + to_string(response.after_write_us) + " us after write\n" + "Payload " +
        to_string(response.payload_size) + " bytes | retained " + to_string(response.packet.payload.size()) + "\n";
    if (response.payload_truncated) {
        text += "Payload retention limit reached; these bytes are a prefix.\nHex prefix: " + encode_packet_hex(response.packet.payload) + "\n";
    } else {
        text += describe_packet(response.packet, response.context);
    }
    if (response.validation_failed) {
        text += "The original event reported a payload validation failure.\n";
    }
    return text;
}

expected<string, string> serialize_packet_campaign_evidence(const PacketCampaignSnapshot& campaign) {
    const auto timing = validate_packet_campaign_options(campaign.options);
    if (!timing) {
        return unexpected(timing.error());
    }
    if (!campaign.run_id || !campaign.session || campaign.batch_id.empty() || campaign.batch_id.size() > MAXIMUM_BATCH_ID_CHARACTERS ||
        campaign.cases.empty() || campaign.cases.size() > MAXIMUM_MUTATION_CASES || campaign.message.size() > MAXIMUM_EVIDENCE_ERROR_CHARACTERS ||
        campaign.capture_session_id.size() > MAXIMUM_CAPTURE_SESSION_CHARACTERS || !is_supported_interception_protocol(campaign.context.protocol_version) ||
        campaign.context.state != ProtocolState::Play ||
        (campaign.context.direction != PacketDirection::ClientToServer && campaign.context.direction != PacketDirection::ServerToClient)) {
        return unexpected("No bounded campaign result is available to save.");
    }
    json cases = json::array();
    size_t previous_index = 0;
    for (const auto& item : campaign.cases) {
        if (item.index <= previous_index || item.index > MAXIMUM_MUTATION_CASES ||
            (item.status == PacketCampaignCaseStatus::Written && (!item.send_sequence || !item.packet)) ||
            packet_campaign_window_name(item.responses.status) == "invalid") {
            return unexpected("Campaign case identity or write metadata is inconsistent.");
        }
        previous_index = item.index;
        if (item.error.size() > MAXIMUM_EVIDENCE_ERROR_CHARACTERS || item.responses.packets.size() > MAXIMUM_CAMPAIGN_RESPONSES ||
            item.responses.retained_bytes > MAXIMUM_CAMPAIGN_RESPONSE_BYTES || (item.packet && item.packet->payload.size() > MAXIMUM_MUTATION_PAYLOAD)) {
            return unexpected("Campaign evidence exceeds its retention limits.");
        }
        const auto& responses = item.responses;
        if (responses.observed_packets < responses.packets.size() || responses.omitted_packets != responses.observed_packets - responses.packets.size() ||
            responses.player_corrections > responses.observed_packets ||
            responses.inventory_updates > responses.observed_packets - responses.player_corrections ||
            responses.disconnect_packets > responses.observed_packets - responses.player_corrections - responses.inventory_updates) {
            return unexpected("Campaign observation counts are inconsistent.");
        }
        size_t retained = 0;
        for (const auto& packet : item.responses.packets) {
            if (packet.packet.payload.size() > MAXIMUM_CAMPAIGN_RESPONSE_PAYLOAD || packet.packet.payload.size() > packet.payload_size ||
                packet.payload_truncated != (packet.packet.payload.size() < packet.payload_size) ||
                packet.context.protocol_version != campaign.context.protocol_version || packet.context.state != ProtocolState::Play ||
                packet.context.direction != PacketDirection::ServerToClient || packet.kind != response_kind(packet.packet, packet.context)) {
                return unexpected("Campaign response payload metadata is inconsistent.");
            }
            retained += packet.packet.payload.size();
        }
        if (retained != item.responses.retained_bytes) {
            return unexpected("Campaign response byte count is inconsistent.");
        }
        cases.push_back({{"index", item.index}, {"status", packet_campaign_case_status_name(item.status)},
            {"send_sequence", item.send_sequence ? json(*item.send_sequence) : json(nullptr)},
            {"candidate_packet_id", item.packet ? json(item.packet->identifier) : json(nullptr)},
            {"candidate_payload_hex", item.packet ? json(encode_packet_hex(item.packet->payload)) : json(nullptr)},
            {"written_at_unix_us", item.written_timestamp_unix_us ? json(item.written_timestamp_unix_us) : json(nullptr)}, {"error", item.error},
            {"responses", responses_json(item.responses)}});
    }
    json saved{{"schema_version", CAMPAIGN_EVIDENCE_SCHEMA_VERSION}, {"kind", "m1tmc_campaign_evidence"}, {"run_id", campaign.run_id},
        {"session", campaign.session}, {"batch_id", campaign.batch_id},
        {"capture_session_id", campaign.capture_session_id.empty() ? json(nullptr) : json(campaign.capture_session_id)},
        {"source_sequence", campaign.source_sequence}, {"context", context_json(campaign.context)}, {"status", packet_campaign_status_name(campaign.status)},
        {"message", campaign.message}, {"session_closed", campaign.session_closed},
        {"session_closed_at_unix_us", campaign.session_closed_timestamp_unix_us ? json(campaign.session_closed_timestamp_unix_us) : json(nullptr)},
        {"options",
            {{"first_case", campaign.options.first_case}, {"last_case", campaign.options.last_case}, {"delay_ms", campaign.options.delay_ms},
                {"write_timeout_ms", campaign.options.write_timeout_ms}, {"response_ms", campaign.options.response_ms}}},
        {"observation_point", "original_server_packets_after_confirmed_socket_write"}, {"causal_attribution", false}, {"minecraft_acceptance_confirmed", false},
        {"cases", move(cases)}};
    string text = saved.dump(2) + '\n';
    if (text.size() > MAXIMUM_CAMPAIGN_EVIDENCE_BYTES) {
        return unexpected("Campaign evidence exceeds 4 MiB.");
    }
    return text;
}

expected<void, string> save_packet_campaign_evidence(const path& file, const PacketCampaignSnapshot& campaign) {
    const auto text = serialize_packet_campaign_evidence(campaign);
    if (!text) {
        return unexpected(text.error());
    }
    if (file.empty() || file.native().size() > MAXIMUM_EVIDENCE_PATH_CHARACTERS || file.native().find(path::value_type{}) != path::string_type::npos) {
        return unexpected("Choose a nonempty evidence path of at most 4096 characters.");
    }
    ofstream output(file, ios::binary | ios::out | ios::noreplace);
    if (!output) {
        return unexpected("Could not create the evidence file. Choose a writable path that does not already exist.");
    }
    output.write(text->data(), static_cast<streamsize>(text->size()));
    output.close();
    if (!output) {
        error_code ignored;
        remove(file, ignored);
        return unexpected("Could not finish writing campaign evidence.");
    }
    return {};
}

}
