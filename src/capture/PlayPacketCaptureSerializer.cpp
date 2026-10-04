#include "capture/PlayPacketCaptureSerializer.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <span>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace m1tmc {

using nlohmann::ordered_json;
using std::byte;
using std::decay_t;
using std::is_same_v;
using std::int32_t;
using std::optional;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::visit;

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
        case ProtocolState::Handshake: return "handshake";
        case ProtocolState::Status: return "status";
        case ProtocolState::Login: return "login";
        case ProtocolState::Configuration: return "configuration";
        case ProtocolState::Play: return "play";
    }
    return "unknown";
}

string_view action_name(PlayPacketTransformAction action) {
    switch (action) {
        case PlayPacketTransformAction::Pass: return "pass";
        case PlayPacketTransformAction::Modify: return "modify";
        case PlayPacketTransformAction::Drop: return "drop";
    }
    return "unknown";
}

string_view error_name(PlayPacketDecodeError error) {
    switch (error) {
        case PlayPacketDecodeError::UnsupportedPacketContext: return "unsupported_packet_context";
        case PlayPacketDecodeError::InvalidPacketData: return "invalid_packet_data";
        case PlayPacketDecodeError::UnexpectedPacketIdentifier: return "unexpected_packet_identifier";
        case PlayPacketDecodeError::TrailingPacketData: return "trailing_packet_data";
    }
    return "unknown";
}

string_view error_name(PlayPacketTransformError error) {
    switch (error) {
        case PlayPacketTransformError::PacketDecodingFailed: return "packet_decoding_failed";
        case PlayPacketTransformError::PacketEncodingFailed: return "packet_encoding_failed";
        case PlayPacketTransformError::InvalidRuleDefinition: return "invalid_rule_definition";
        case PlayPacketTransformError::InvalidRuleResult: return "invalid_rule_result";
    }
    return "unknown";
}

string_view error_name(PlayPacketTransformApplyError error) {
    switch (error) {
        case PlayPacketTransformApplyError::InvalidTransformResult: return "invalid_transform_result";
        case PlayPacketTransformApplyError::PacketEncodingFailed: return "packet_encoding_failed";
        case PlayPacketTransformApplyError::PacketCompressionFailed: return "packet_compression_failed";
    }
    return "unknown";
}

ordered_json typed_fields(const TypedPlayPacket& packet) {
    return visit([](const auto& typed) -> ordered_json {
        using Packet = decay_t<decltype(typed)>;
        if constexpr (is_same_v<Packet, DifficultyPacket>) {
            return {{"difficulty", typed.difficulty}, {"locked", typed.locked}};
        } else if constexpr (is_same_v<Packet, HeldItemSlotPacket>) {
            return {{"slot", typed.slot}};
        } else {
            return {{"keep_alive_id", typed.identifier}};
        }
    }, packet);
}

string packet_record(int32_t identifier, span<const byte> payload, const PacketContext& context, const optional<TypedPlayPacket>& typed, CapturePayloadMode mode, bool reuse_payload = false) {
    ordered_json record;
    record["id"] = identifier;
    const auto name = get_play_packet_name(identifier, context);
    record["name"] = name ? ordered_json(*name) : ordered_json(nullptr);
    record["payload_size"] = payload.size();
    if (mode == CapturePayloadMode::Metadata) return record.dump();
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

}

string serialize_play_packet_event_json(const PlayPacketEvent& event, CapturePayloadMode payload_mode, std::uint64_t additional_dropped_events) {
    const auto& original = event.original;
    ordered_json record;
    record["schema_version"] = 3;
    record["payload_mode"] = payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
    record["event"] = event.interception ? "play_packet_interception" : event.delivery ? (event.delivery->held_sequence ? "play_packet_interception_delivery" : "play_packet_delivery") : event.injected ? "play_packet_injected" : "play_packet_processed";
    if (event.injected) {
        record["delivery_status"] = "queued";
        record["send_sequence"] = event.sequence;
        if (event.draft_id) {
            record["draft_id"] = *event.draft_id;
        }
        if (event.replay_of) {
            record["replay_of"] = *event.replay_of;
        }
    }
    record["session_id"] = event.session_id;
    record["sequence"] = event.sequence;
    record["timestamp_unix_us"] = event.timestamp_unix_us;
    record["elapsed_us"] = event.elapsed_us;
    record["dropped_events_before"] = event.dropped_events_before + additional_dropped_events;
    record["protocol"] = original.context.protocol_version;
    record["state"] = state_name(original.context.state);
    record["direction"] = original.context.direction == PacketDirection::ClientToServer ? "client_to_server" : "server_to_client";
    if (event.interception) {
        record["held_sequence"] = event.interception->held_sequence;
        record["action"] = event.interception->action;
        record["buffered_frames"] = event.interception->buffered_frames;
        record["buffered_bytes"] = event.interception->buffered_bytes;
        if (event.interception->replacement) {
            const auto& packet = *event.interception->replacement;
            const auto typed = decode_typed_play_packet(packet, original.context);
            record["replacement"] = ordered_json::parse(packet_record(packet.identifier, packet.payload, original.context, typed ? *typed : optional<TypedPlayPacket>{}, payload_mode));
        }
        record["packet_id"] = original.identifier;
        return record.dump();
    }
    if (event.delivery) {
        if (event.delivery->held_sequence) {
            record["release_sequence"] = event.delivery->send_sequence;
            record["held_sequence"] = *event.delivery->held_sequence;
        } else record["send_sequence"] = event.delivery->send_sequence;
        record["delivery_status"] = event.delivery->written ? "written" : "failed";
        record["packet_id"] = original.identifier;
        record["error"] = event.delivery->written ? ordered_json(nullptr) : ordered_json(event.delivery->error);
        return record.dump();
    }
    const string original_record = packet_record(original.identifier, original.payload, original.context, event.typed_packet, payload_mode);
    record["processing_status"] = event.decode_error ? "decode_error" : event.transform_error ? "transform_error" : event.apply_error ? "apply_error" : "ok";
    record["decode_error"] = event.decode_error ? ordered_json(error_name(*event.decode_error)) : ordered_json(nullptr);
    record["transform_error"] = event.transform_error ? ordered_json(error_name(*event.transform_error)) : ordered_json(nullptr);
    record["apply_error"] = event.apply_error ? ordered_json(error_name(*event.apply_error)) : ordered_json(nullptr);
    record["transform"] = nullptr;
    string result_record = "null";
    if (event.transform) {
        ordered_json rules = ordered_json::array();
        for (const auto& rule : event.transform->applied_rules) {
            rules.push_back({{"rule", rule.rule_name}, {"action", action_name(rule.action)}});
        }
        record["transform"] = {{"action", action_name(event.transform->action)}, {"rules", rules}};
        if (!event.decode_error && !event.transform_error && !event.apply_error) {
            if (event.transform->action == PlayPacketTransformAction::Pass) {
                result_record = "{\"ref\":\"original\"}";
            } else if (event.transform->action == PlayPacketTransformAction::Modify && event.transform->packet) {
                const auto& packet = *event.transform->packet;
                const auto typed = decode_typed_play_packet(packet, original.context);
                if (packet.identifier == original.identifier && packet.payload == original.payload) {
                    result_record = "{\"ref\":\"original\"}";
                } else {
                    result_record = packet_record(packet.identifier, packet.payload, original.context, typed ? *typed : optional<TypedPlayPacket>{}, payload_mode, packet.payload == original.payload);
                }
            }
        }
    }
    string encoded = record.dump();
    encoded.pop_back();
    encoded.reserve(encoded.size() + original_record.size() + result_record.size() + 32);
    encoded += ",\"original\":";
    encoded += original_record;
    encoded += ",\"result\":";
    encoded += result_record;
    encoded += '}';
    return encoded;
}

}
