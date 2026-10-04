#include "protocol/play/PlayPacketConsoleLogger.hpp"
#include "protocol/play/PlayPacketLogging.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <iostream>
#include <string_view>
#include <syncstream>
#include <variant>
#include <type_traits>
namespace m1tmc {

using std::cout;
using std::osyncstream;
using std::string_view;
using std::byte;
using std::min;
using std::span;
using std::string;
using std::to_integer;
using std::visit;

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
        osyncstream(cout) << "Interception " << event.interception->held_sequence << ": " << event.interception->action << ", " << get_direction_name(direction) << ", buffered=" << event.interception->buffered_frames << " frames/" << event.interception->buffered_bytes << " bytes, session=" << event.session_id << '\n';
        return;
    }
    if (event.delivery) {
        osyncstream output(cout);
        if (event.delivery->held_sequence) output << "Interception release " << event.delivery->send_sequence << " (held " << *event.delivery->held_sequence << ")";
        else output << "Send " << event.delivery->send_sequence;
        output << (event.delivery->written ? " written to socket" : " failed") << ", session=" << event.session_id;
        if (!event.delivery->written) output << ": " << event.delivery->error;
        output << '\n';
        return;
    }
    if (event.injected) {
        osyncstream(cout) << get_direction_name(direction) << " injected Play packet queued: id=" << event.original.identifier << ", payload=" << event.original.payload.size() << " bytes, session=" << event.session_id << ", sequence=" << event.sequence << '\n';
        return;
    }
    if (event.decode_error) {
        osyncstream(cout) << get_direction_name(direction) << " typed Play packet was malformed.\n";
        return;
    }
    if (event.typed_packet && should_log_play_packet(event.original.identifier, event.original.context, log_mode)) {
        log_typed_play_packet(*event.typed_packet, direction);
    } else {
        log_play_packet_observation(event.original, log_mode);
    }
    if (event.transform_error) {
        osyncstream(cout) << get_direction_name(direction) << " Play packet transformation failed.\n";
    } else if (event.apply_error) {
        osyncstream(cout) << get_direction_name(direction) << " Play packet transformation could not be applied.\n";
    } else if (event.transform) {
        log_play_packet_transform(*event.transform, direction);
    }
}

void log_play_packet_transform(const PlayPacketTransformResult& result, PacketDirection direction) {
    if (result.applied_rules.empty()) {
        return;
    }

    osyncstream output(cout);
    for (const auto& record : result.applied_rules) {
        const string_view action = record.action == PlayPacketTransformAction::Drop ? "dropped" : "transformed";
        output << get_direction_name(direction) << " Play packet " << action << " by " << record.rule_name << ".\n";
    }
}

void log_typed_play_packet(const TypedPlayPacket& packet, PacketDirection direction) {
    visit(
        [direction](const auto& typed_packet) {
            using Packet = std::decay_t<decltype(typed_packet)>;

            osyncstream output(cout);
            if constexpr (std::is_same_v<Packet, KeepAlivePacket>) {
                output << get_direction_name(direction) << " KEEP ALIVE\n" << "  ID: " << typed_packet.identifier << '\n';
            } else if constexpr (std::is_same_v<Packet, DifficultyPacket>) {
                output << get_direction_name(direction) << " DIFFICULTY\n" << "  Difficulty: " << static_cast<std::int32_t>(typed_packet.difficulty) << '\n' << "  Locked:     " << (typed_packet.locked ? "yes" : "no") << '\n';
            } else if constexpr (std::is_same_v<Packet, HeldItemSlotPacket>) {
                output << get_direction_name(direction) << " HELD ITEM SLOT\n" << "  Slot: " << typed_packet.slot << '\n';
            }
        },
        packet
    );
}

}
