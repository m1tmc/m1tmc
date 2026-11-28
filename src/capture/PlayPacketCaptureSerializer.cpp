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

ordered_json packet_record(int32_t identifier, std::size_t payload_size, const PacketContext& context, std::optional<string_view> observed_name = {}) {
    ordered_json record;
    record["id"] = identifier;
    const auto name = observed_name ? observed_name : get_play_packet_name(identifier, context);
    record["name"] = name ? ordered_json(*name) : ordered_json(nullptr);
    record["payload_size"] = payload_size;

    return record;
}

string packet_event_record(const ordered_json& record, string_view packet_field, ordered_json packet, span<const byte> payload, CapturePayloadMode mode, string_view suffix) {
    constexpr string_view payload_prefix = ",\"payload_hex\":\"";
    constexpr string_view payload_end = "\"}";

    const bool full = mode == CapturePayloadMode::Full;

    if (full) {
        packet["decoded"] = nullptr;
    }

    string packet_metadata = packet.dump();

    if (full) {
        packet_metadata.pop_back();
    }

    string encoded = record.dump();
    encoded.pop_back();
    const auto payload_bytes = full ? payload_prefix.size() + payload.size() * 2 + payload_end.size() : 0;
    encoded.reserve(encoded.size() + packet_field.size() + packet_metadata.size() + payload_bytes + suffix.size());

    encoded += packet_field;
    encoded += packet_metadata;

    if (full) {
        encoded += payload_prefix;
        append_hex(encoded, payload);
        encoded += payload_end;
    }

    encoded += suffix;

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
        const auto& interception = *event.interception;
        record["held_sequence"] = interception.held_sequence;
        record["action"] = interception.action;
        record["buffered_frames"] = interception.buffered_frames;
        record["buffered_bytes"] = interception.buffered_bytes;

        if (!interception.replacement) {
            record["packet_id"] = original.identifier;
            return record.dump();
        }

        const auto& replacement = *interception.replacement;
        const string suffix = ",\"packet_id\":" + std::to_string(original.identifier) + '}';

        return packet_event_record(record, ",\"replacement\":", packet_record(replacement.identifier, replacement.payload.size(), original.context), replacement.payload, payload_mode, suffix);
    }

    if (event.delivery) {
        append_delivery_fields(record, event);
        return record.dump();
    }

    record["processing_status"] = event.decode_error ? "decode_error" : "ok";
    record["decode_error"] = event.decode_error ? ordered_json(error_name(*event.decode_error)) : ordered_json(nullptr);
    record["transform_error"] = nullptr;
    record["apply_error"] = nullptr;
    record["transform"] = event.decode_error ? ordered_json(nullptr) : ordered_json{{"action", "pass"}, {"rules", ordered_json::array()}};
    const string_view result = event.decode_error ? ",\"result\":null}" : ",\"result\":{\"ref\":\"original\"}}";

    return packet_event_record(record, ",\"original\":", packet_record(original.identifier, original.payload.size(), original.context, original.name), original.payload, payload_mode, result);
}

}
