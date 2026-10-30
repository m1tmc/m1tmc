// SPDX-License-Identifier: MPL-2.0

#include "capture/PlayPacketCaptureSerializer.hpp"

#include "codec/Hex.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

using nlohmann::ordered_json;
using std::byte;
using std::int32_t;
using std::span;
using std::string;
using std::string_view;

namespace {

string_view state_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake:
            return "handshake";
        case ProtocolState::Status:
            return "status";
        case ProtocolState::Login:
            return "login";
        case ProtocolState::Configuration:
            return "configuration";
        case ProtocolState::Play:
            return "play";
    }
    return "unknown";
}

string_view error_name(PacketValidationError error) {
    if (error == PacketValidationError::TrailingPacketData) {
        return "trailing_packet_data";
    }
    return "invalid_packet_data";
}

string_view event_name(const PlayPacketEvent& event) {
    if (event.interception) {
        return "play_packet_interception";
    }
    if (event.delivery) {
        if (event.delivery->held_sequence) {
            return "play_packet_interception_delivery";
        }
        return "play_packet_delivery";
    }
    if (event.injected) {
        return "play_packet_injected";
    }
    return "play_packet_processed";
}

string_view processing_status(const PlayPacketEvent& event) {
    if (event.decode_error) {
        return "decode_error";
    }
    return "ok";
}

string packet_record(
    int32_t identifier, span<const byte> payload, const PacketContext& context, CapturePayloadMode mode, std::optional<string_view> observed_name = {}) {
    ordered_json record;
    record["id"] = identifier;
    const auto name = observed_name ? observed_name : get_play_packet_name(identifier, context);
    record["name"] = name ? ordered_json(*name) : ordered_json(nullptr);
    record["payload_size"] = payload.size();
    if (mode == CapturePayloadMode::Metadata) {
        return record.dump();
    }
    record["decoded"] = nullptr;
    string encoded = record.dump();
    encoded.pop_back();
    encoded += ",\"payload_hex\":\"";
    append_hex(encoded, payload);
    encoded += "\"}";
    return encoded;
}

void append_injection_fields(ordered_json& record, const PlayPacketEvent& event) {
    if (!event.injected) {
        return;
    }
    record["delivery_status"] = "queued";
    record["send_sequence"] = event.sequence;
    if (event.draft_id) {
        record["draft_id"] = *event.draft_id;
    }
    if (event.replay_of) {
        record["replay_of"] = *event.replay_of;
    }
}

void append_interception_fields(ordered_json& record, const PlayPacketEvent& event, CapturePayloadMode mode) {
    const auto& interception = *event.interception;
    const auto& context = event.original.context;
    record["held_sequence"] = interception.held_sequence;
    record["action"] = interception.action;
    record["buffered_frames"] = interception.buffered_frames;
    record["buffered_bytes"] = interception.buffered_bytes;
    if (interception.replacement) {
        const auto& packet = *interception.replacement;
        const string replacement = packet_record(packet.identifier, packet.payload, context, mode);
        record["replacement"] = ordered_json::parse(replacement);
    }
    record["packet_id"] = event.original.identifier;
}

void append_delivery_fields(ordered_json& record, const PlayPacketEvent& event) {
    const auto& delivery = *event.delivery;
    if (delivery.held_sequence) {
        record["release_sequence"] = delivery.send_sequence;
        record["held_sequence"] = *delivery.held_sequence;
    } else {
        record["send_sequence"] = delivery.send_sequence;
    }
    record["delivery_status"] = delivery.written ? "written" : "failed";
    record["packet_id"] = event.original.identifier;
    record["error"] = delivery.written ? ordered_json(nullptr) : ordered_json(delivery.error);
}

void append_processing_fields(ordered_json& record, const PlayPacketEvent& event) {
    record["processing_status"] = processing_status(event);
    record["decode_error"] = event.decode_error ? ordered_json(error_name(*event.decode_error)) : ordered_json(nullptr);
    record["transform_error"] = nullptr;
    record["apply_error"] = nullptr;
    record["transform"] = event.decode_error ? ordered_json(nullptr) : ordered_json{{"action", "pass"}, {"rules", ordered_json::array()}};
}

}

string serialize_play_packet_event_json(const PlayPacketEvent& event, CapturePayloadMode payload_mode, std::uint64_t additional_dropped_events) {
    const auto& original = event.original;
    ordered_json record;
    record["schema_version"] = 3;
    record["payload_mode"] = payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
    record["event"] = event_name(event);
    append_injection_fields(record, event);
    record["session_id"] = event.session_id;
    record["sequence"] = event.sequence;
    record["timestamp_unix_us"] = event.timestamp_unix_us;
    record["elapsed_us"] = event.elapsed_us;
    record["dropped_events_before"] = event.dropped_events_before + additional_dropped_events;
    record["protocol"] = original.context.protocol_version;
    record["state"] = state_name(original.context.state);
    record["direction"] = original.context.direction == PacketDirection::ClientToServer ? "client_to_server" : "server_to_client";
    if (event.interception) {
        append_interception_fields(record, event, payload_mode);
        return record.dump();
    }
    if (event.delivery) {
        append_delivery_fields(record, event);
        return record.dump();
    }

    const string original_packet = packet_record(original.identifier, original.payload, original.context, payload_mode, original.name);
    append_processing_fields(record, event);
    const string result_packet = event.decode_error ? "null" : "{\"ref\":\"original\"}";
    string encoded = record.dump();
    encoded.pop_back();
    encoded.reserve(encoded.size() + original_packet.size() + result_packet.size() + 32);
    encoded += ",\"original\":";
    encoded += original_packet;
    encoded += ",\"result\":";
    encoded += result_packet;
    encoded += '}';
    return encoded;
}

}
