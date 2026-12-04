// SPDX-License-Identifier: MPL-2.0

#include "app/PacketLogging.hpp"

#include "protocol/play/PlayPacketName.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

using std::byte;
using std::cout;
using std::int32_t;
using std::min;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;

namespace {

constexpr char HEX_DIGITS[] = "0123456789abcdef";
constexpr size_t HEX_PREVIEW_BYTE_COUNT = 32;

bool is_important_play_packet(string_view name) {
    return name == "custom_payload" ||
        name == "kick_disconnect" ||
        name == "disconnect" ||
        name == "login" ||
        name == "respawn" ||
        name == "start_configuration" ||
        name == "configuration_acknowledged" ||
        name == "transfer" ||
        name == "resource_pack_send" ||
        name == "add_resource_pack" ||
        name == "resource_pack_receive" ||
        name == "remove_resource_pack";
}

string_view phase_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake:
            return "HANDSHAKE";
        case ProtocolState::Status:
            return "STATUS";
        case ProtocolState::Login:
            return "LOGIN";
        case ProtocolState::Configuration:
            return "CONFIGURATION";
        case ProtocolState::Play:
            return "PLAY";
    }
    return "UNKNOWN";
}

string_view get_direction_name(PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return "Client -> server";
    }

    return "Server -> client";
}

string encode_hex_preview(span<const byte> data) {
    const size_t byte_count = min(data.size(), HEX_PREVIEW_BYTE_COUNT);

    string encoded;
    encoded.reserve(byte_count * 3);

    for (size_t index = 0; index < byte_count; ++index) {
        if (index != 0) {
            encoded.push_back(' ');
        }

        const unsigned int value = to_integer<unsigned int>(data[index]);
        encoded.push_back(HEX_DIGITS[(value >> 4) & 0x0F]);
        encoded.push_back(HEX_DIGITS[value & 0x0F]);
    }

    if (data.size() > byte_count) {
        encoded += " ...";
    }

    return encoded;
}

void log_play_packet_observation(const PlayPacketEvent& event, PlayLogMode log_mode) {
    const auto& observation = event.original;

    if (!should_log_play_packet(observation.identifier, observation.context, log_mode)) {
        return;
    }

    SynchronizedOutput output(cout);
    output << "[INFO] [Packet] " << get_direction_name(observation.context.direction) << ' ' << phase_name(observation.context.state)
           << " packet | " << observation.name.value_or("unknown") << " | id=" << observation.identifier
           << " | " << observation.payload.size() << " bytes | session=" << event.session_id << " | sequence=" << event.sequence;

    if (log_mode == PlayLogMode::All &&
        !observation.payload.empty() &&
        observation.context.state != ProtocolState::Login) {
        output << " | Hex: " << encode_hex_preview(observation.payload);
    }

    output << '\n';
}

}

bool should_log_play_packet(int32_t packet_identifier, const PacketContext& context, PlayLogMode log_mode) {
    if (log_mode == PlayLogMode::All) {
        return true;
    }

    if (log_mode == PlayLogMode::None) {
        return false;
    }

    if (context.state == ProtocolState::Configuration) {
        return get_configuration_custom_payload_identifier(context) == packet_identifier || get_finish_configuration_identifier(context) == packet_identifier;
    }

    if (context.state != ProtocolState::Play) {
        return true;
    }

    const auto packet_name = get_play_packet_name(packet_identifier, context);

    if (!packet_name) {
        return true;
    }

    return is_important_play_packet(*packet_name);
}

void log_play_packet_event(const PlayPacketEvent& event, PlayLogMode log_mode) {
    const auto direction = event.original.context.direction;

    if (event.interception) {
        const auto& decision = *event.interception;
        SynchronizedOutput(cout) << "[INFO] [Interception] Interception " << decision.held_sequence << ": " << decision.action << ", " << get_direction_name(direction)
                          << ", buffered=" << decision.buffered_frames << " frames/" << decision.buffered_bytes << " bytes, session=" << event.session_id
                          << '\n';
        return;
    }

    if (event.delivery) {
        SynchronizedOutput output(cout);
        const auto& delivery = *event.delivery;

        output << (delivery.written ? "[INFO] [Forwarding] " : "[ERROR] [Forwarding] ");

        if (delivery.held_sequence) {
            output << "Interception release " << delivery.send_sequence << " (held " << *delivery.held_sequence << ")";
        } else {
            output << "Send " << delivery.send_sequence;
        }

        output << (delivery.written ? " written to socket" : " failed") << ", session=" << event.session_id;
        if (!delivery.written) {
            output << ": " << delivery.error;
        }

        output << '\n';
        return;
    }

    if (event.injected) {
        SynchronizedOutput(cout) << "[INFO] [Forwarding] " << get_direction_name(direction) << " injected Play packet queued: id=" << event.original.identifier
                          << ", payload=" << event.original.payload.size() << " bytes, session=" << event.session_id << ", sequence=" << event.sequence << '\n';
        return;
    }

    if (event.decode_error) {
        SynchronizedOutput(cout) << "[WARN] [Protocol] " << get_direction_name(direction) << ' ' << phase_name(event.original.context.state)
                          << " packet failed validation | id=" << event.original.identifier << " | session=" << event.session_id
                          << " | sequence=" << event.sequence << '\n';
        return;
    }

    log_play_packet_observation(event, log_mode);
}

}
