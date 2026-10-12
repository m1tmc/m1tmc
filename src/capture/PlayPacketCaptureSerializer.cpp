#include "capture/PlayPacketCaptureSerializer.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace m1tmc {

using nlohmann::ordered_json;
using std::byte;
using std::get;
using std::get_if;
using std::int32_t;
using std::optional;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;

namespace {

void append_hex_payload(string& encoded, span<const byte> payload) {
    constexpr string_view digits = "0123456789abcdef";
    const auto offset = encoded.size();
    encoded.resize(offset + payload.size() * 2);
    auto* destination = encoded.data() + offset;
    for (const byte value : payload) {
        const auto number = to_integer<unsigned int>(value);
        *destination++ = digits[number >> 4];
        *destination++ = digits[number & 0x0F];
    }
}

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

string_view action_name(PlayPacketTransformAction action) {
    switch (action) {
        case PlayPacketTransformAction::Pass:
            return "pass";
        case PlayPacketTransformAction::Modify:
            return "modify";
        case PlayPacketTransformAction::Drop:
            return "drop";
    }
    return "unknown";
}

string_view error_name(PlayPacketDecodeError error) {
    switch (error) {
        case PlayPacketDecodeError::UnsupportedPacketContext:
            return "unsupported_packet_context";
        case PlayPacketDecodeError::InvalidPacketData:
            return "invalid_packet_data";
        case PlayPacketDecodeError::UnexpectedPacketIdentifier:
            return "unexpected_packet_identifier";
        case PlayPacketDecodeError::TrailingPacketData:
            return "trailing_packet_data";
    }
    return "unknown";
}

string_view error_name(PlayPacketTransformError error) {
    switch (error) {
        case PlayPacketTransformError::PacketDecodingFailed:
            return "packet_decoding_failed";
        case PlayPacketTransformError::PacketEncodingFailed:
            return "packet_encoding_failed";
        case PlayPacketTransformError::InvalidRuleDefinition:
            return "invalid_rule_definition";
        case PlayPacketTransformError::InvalidRuleResult:
            return "invalid_rule_result";
    }
    return "unknown";
}

string_view error_name(PlayPacketTransformApplyError error) {
    switch (error) {
        case PlayPacketTransformApplyError::InvalidTransformResult:
            return "invalid_transform_result";
        case PlayPacketTransformApplyError::PacketEncodingFailed:
            return "packet_encoding_failed";
        case PlayPacketTransformApplyError::PacketCompressionFailed:
            return "packet_compression_failed";
    }
    return "unknown";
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
    if (event.transform_error) {
        return "transform_error";
    }
    if (event.apply_error) {
        return "apply_error";
    }
    return "ok";
}

ordered_json typed_fields(const TypedPlayPacket& packet) {
    if (const auto* difficulty = get_if<DifficultyPacket>(&packet)) {
        return {{"difficulty", difficulty->difficulty}, {"locked", difficulty->locked}};
    }
    if (const auto* held_slot = get_if<HeldItemSlotPacket>(&packet)) {
        return {{"slot", held_slot->slot}};
    }
    return {{"keep_alive_id", get<KeepAlivePacket>(packet).identifier}};
}

optional<TypedPlayPacket> decode_capture_packet(const MinecraftPacket& packet, const PacketContext& context) {
    const auto decoded = decode_typed_play_packet(packet, context);
    if (decoded) {
        return *decoded;
    }
    return {};
}

string packet_record(int32_t identifier, span<const byte> payload, const PacketContext& context,
    const optional<TypedPlayPacket>& typed, CapturePayloadMode mode, bool reuse_payload = false) {
    ordered_json record;
    record["id"] = identifier;
    const auto name = get_play_packet_name(identifier, context);
    record["name"] = name ? ordered_json(*name) : ordered_json(nullptr);
    record["payload_size"] = payload.size();
    if (mode == CapturePayloadMode::Metadata) {
        return record.dump();
    }
    record["decoded"] = typed ? typed_fields(*typed) : ordered_json(nullptr);
    if (reuse_payload) {
        record["payload_ref"] = "original.payload_hex";
        return record.dump();
    }
    string encoded = record.dump();
    encoded.pop_back();
    encoded += ",\"payload_hex\":\"";
    append_hex_payload(encoded, payload);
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
        const auto typed = decode_capture_packet(packet, context);
        const string replacement = packet_record(packet.identifier, packet.payload, context, typed, mode);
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
    record["transform_error"] = event.transform_error ? ordered_json(error_name(*event.transform_error)) : ordered_json(nullptr);
    record["apply_error"] = event.apply_error ? ordered_json(error_name(*event.apply_error)) : ordered_json(nullptr);
    record["transform"] = nullptr;
    if (event.transform) {
        ordered_json rules = ordered_json::array();
        for (const auto& rule : event.transform->applied_rules) {
            rules.push_back({{"rule", rule.rule_name}, {"action", action_name(rule.action)}});
        }
        record["transform"] = {{"action", action_name(event.transform->action)}, {"rules", rules}};
    }
}

string result_record(const PlayPacketEvent& event, CapturePayloadMode mode) {
    if (!event.transform || event.decode_error || event.transform_error || event.apply_error) {
        return "null";
    }
    const auto& transform = *event.transform;
    if (transform.action == PlayPacketTransformAction::Pass) {
        return "{\"ref\":\"original\"}";
    }
    if (transform.action != PlayPacketTransformAction::Modify || !transform.packet) {
        return "null";
    }
    const auto& original = event.original;
    const auto& packet = *transform.packet;
    const bool same_payload = packet.payload == original.payload;
    if (packet.identifier == original.identifier && same_payload) {
        return "{\"ref\":\"original\"}";
    }
    const auto typed = decode_capture_packet(packet, original.context);
    return packet_record(packet.identifier, packet.payload, original.context, typed, mode, same_payload);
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

    const string original_packet = packet_record(original.identifier, original.payload, original.context, event.typed_packet, payload_mode);
    append_processing_fields(record, event);
    const string result_packet = result_record(event, payload_mode);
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
