// SPDX-License-Identifier: MPL-2.0

#include "events/PlayPacketEventSource.hpp"

#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace m1tmc {

using std::atomic;
using std::int32_t;
using std::optional;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::nanoseconds;
using std::chrono::steady_clock;
using std::chrono::system_clock;

namespace {

atomic<uint64_t> next_session_id{1};
const string RUN_ID = to_string(duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count());

}

PlayPacketEventSource::PlayPacketEventSource() : session_id(RUN_ID + "-" + to_string(next_session_id.fetch_add(1))), started_at(steady_clock::now()) {
}

PlayPacketEvent PlayPacketEventSource::make_event(MinecraftPacket packet, const PacketContext& context) {
    auto event = make_base_event();
    const auto checked = validate_play_packet(packet, context);

    if (!checked) {
        event.decode_error = checked.error();
    }

    auto name = get_play_packet_name(packet.identifier, context);

    if (const auto identifiers = get_login_packet_identifiers(context)) {
        const auto data = encode_minecraft_packet(packet);
        bool valid = true;

        if (context.direction == PacketDirection::ClientToServer) {
            if (packet.identifier == identifiers->start) {
                name = "login_start";
                valid = data && decode_login_start_packet(*data, context).has_value();
            } else if (packet.identifier == identifiers->encryption_response) {
                name = "encryption_response";
                valid = data && decode_encryption_response_packet(*data, context).has_value();
            } else if (packet.identifier == identifiers->acknowledged) {
                name = "login_acknowledged";
                valid = data && decode_login_acknowledged_packet(*data, context).has_value();
            }
        } else if (packet.identifier == identifiers->encryption_request) {
            name = "encryption_request";
            valid = data && decode_encryption_request_packet(*data, context).has_value();
        } else if (packet.identifier == identifiers->set_compression) {
            name = "set_compression";
            valid = data && decode_set_compression_packet(*data, context).has_value();
        } else if (packet.identifier == identifiers->success) {
            name = "login_success";
            valid = data && decode_login_success_packet(*data, context).has_value();
        }

        if (!valid) {
            event.decode_error = PacketValidationError::InvalidPacketData;
        }
    }

    const bool handshake = context.state == ProtocolState::Handshake &&
        context.direction == PacketDirection::ClientToServer &&
        packet.identifier == HANDSHAKE_PACKET_IDENTIFIER;
    const bool status = context.state == ProtocolState::Status &&
        (packet.identifier == STATUS_INFORMATION_PACKET_IDENTIFIER || packet.identifier == STATUS_PING_PACKET_IDENTIFIER);

    if (handshake || status) {
        const auto data = encode_minecraft_packet(packet);
        bool valid = false;

        if (context.state == ProtocolState::Handshake) {
            name = "handshake";
            valid = data && decode_handshake_packet(*data).has_value();
        } else if (packet.identifier == STATUS_PING_PACKET_IDENTIFIER) {
            name = context.direction == PacketDirection::ClientToServer ? "ping" : "pong";
            valid = data && decode_status_ping_packet(*data).has_value();
        } else if (context.direction == PacketDirection::ClientToServer) {
            name = "status_request";
            valid = data && decode_status_request_packet(*data).has_value();
        } else {
            name = "status_response";
            valid = data && decode_status_response_packet(*data).has_value();
        }

        if (!valid) {
            event.decode_error = PacketValidationError::InvalidPacketData;
        }
    }

    if (context.state == ProtocolState::Configuration && get_finish_configuration_identifier(context) == packet.identifier) {
        name = "finish_configuration";
        const auto decoded = decode_finish_configuration_packet(packet, context);

        if (!decoded) {
            if (decoded.error() == ConfigurationPacketDecodeError::TrailingPacketData) {
                event.decode_error = PacketValidationError::TrailingPacketData;
            } else {
                event.decode_error = PacketValidationError::InvalidPacketData;
            }
        }
    }

    if (get_configuration_custom_payload_identifier(context) == packet.identifier) {
        name = "custom_payload";
    }

    event.original = {context, packet.identifier, name, std::move(packet.payload)};

    return event;
}

PlayPacketEvent PlayPacketEventSource::make_received_event(MinecraftPacket packet, const PacketContext& context) {
    const auto received_at = steady_clock::now();
    auto event = make_event(std::move(packet), context);

    event.received_at = received_at;
    event.origin = PlayPacketOrigin::Received;

    return event;
}

PlayPacketEvent PlayPacketEventSource::make_injected_event(MinecraftPacket packet, const PacketContext& context) {
    auto event = make_event(std::move(packet), context);
    event.origin = PlayPacketOrigin::Injected;
    event.injected = true;

    return event;
}

PlayPacketEvent PlayPacketEventSource::make_delivery_event(uint64_t send_sequence, const PacketContext& context, int32_t identifier, bool written, string error, optional<uint64_t> held_sequence) {
    auto event = make_base_event();
    event.original.context = context;
    event.original.identifier = identifier;
    event.delivery = PlayPacketDelivery{send_sequence, written, std::move(error), held_sequence};

    return event;
}

PlayPacketEvent PlayPacketEventSource::make_interception_event(const PacketContext& context, int32_t identifier, uint64_t held_sequence, string action, size_t frames, size_t bytes) {
    auto event = make_base_event();
    event.original.context = context;
    event.original.identifier = identifier;
    event.interception = PlayPacketInterception{held_sequence, std::move(action), frames, bytes};

    return event;
}

PlayPacketEvent PlayPacketEventSource::make_base_event() {
    PlayPacketEvent event;
    event.session_id = session_id;
    event.sequence = next_sequence++;
    event.timestamp_unix_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    event.elapsed_us = duration_cast<microseconds>(steady_clock::now() - started_at).count();

    return event;
}

}
