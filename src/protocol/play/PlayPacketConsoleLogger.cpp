#include "protocol/play/PlayPacketConsoleLogger.hpp"
#include "protocol/play/PlayPacketLogging.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <syncstream>

namespace m1tmc {

using std::byte;
using std::cout;
using std::int32_t;
using std::min;
using std::osyncstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;

namespace {

constexpr char HEX_DIGITS[] = "0123456789abcdef";
constexpr size_t HEX_PREVIEW_BYTE_COUNT = 32;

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

}

void log_play_packet_observation(const PlayPacketObservation& observation, PlayLogMode log_mode) {
    if (!should_log_play_packet(observation.identifier, observation.context, log_mode)) {
        return;
    }

    osyncstream output(cout);
    output << get_direction_name(observation.context.direction) << " PLAY packet\n";

    if (observation.name) {
        output << "  Name:    " << *observation.name << '\n';
    } else {
        output << "  Name:    unknown\n";
    }

    output << "  ID:      " << observation.identifier << '\n'
           << "  Payload: " << observation.payload.size() << " bytes\n";

    if (!observation.payload.empty()) {
        output << "  Hex:     " << encode_hex_preview(observation.payload) << '\n';
    }
}

void log_play_packet_event(const PlayPacketEvent& event, PlayLogMode log_mode) {
    const auto direction = event.original.context.direction;
    if (event.interception) {
        const auto& decision = *event.interception;
        osyncstream(cout)
            << "Interception " << decision.held_sequence << ": " << decision.action
            << ", " << get_direction_name(direction)
            << ", buffered=" << decision.buffered_frames << " frames/" << decision.buffered_bytes
            << " bytes, session=" << event.session_id << '\n';
        return;
    }
    if (event.delivery) {
        osyncstream output(cout);
        const auto& delivery = *event.delivery;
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
        osyncstream(cout)
            << get_direction_name(direction) << " injected Play packet queued: id=" << event.original.identifier
            << ", payload=" << event.original.payload.size() << " bytes, session=" << event.session_id
            << ", sequence=" << event.sequence << '\n';
        return;
    }
    if (event.decode_error) {
        osyncstream(cout) << get_direction_name(direction) << " Play packet failed validation.\n";
        return;
    }
    log_play_packet_observation(event.original, log_mode);
}

}
