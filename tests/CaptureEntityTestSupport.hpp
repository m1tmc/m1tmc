// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"

#include <bit>
#include <utility>

namespace m1tmc::test::capture_entities {

using std::byte;
using std::string;
using std::uint64_t;
using std::vector;

inline PlayPacketEvent packet(uint64_t sequence, const string& name, vector<byte> payload, const string& session = "a") {
    PlayPacketEvent event;
    event.session_id = session;
    event.sequence = sequence;
    event.timestamp_unix_us = static_cast<std::int64_t>(1000 + sequence * 10);
    event.elapsed_us = static_cast<std::int64_t>(sequence * 10);
    event.original = {{772, ProtocolState::Play, PacketDirection::ServerToClient}, play_packet_identifier(772, PacketDirection::ServerToClient, name), {},
        std::move(payload)};
    return event;
}

inline PlayPacketEvent spawn(uint64_t sequence, double x, unsigned char uuid = 1, const string& session = "a") {
    vector<byte> payload{byte{42}};
    payload.insert(payload.end(), 15, byte{0});
    payload.push_back(static_cast<byte>(uuid));
    payload.insert(payload.end(), {byte{145}, byte{1}});
    for (const double value : {x, 64.0, 0.0}) {
        const auto bits = std::bit_cast<uint64_t>(value);
        for (int shift = 56; shift >= 0; shift -= 8) {
            payload.push_back(static_cast<byte>((bits >> shift) & 255));
        }
    }
    payload.insert(payload.end(), 10, byte{0});
    return packet(sequence, "spawn_entity", std::move(payload), session);
}

inline PlayPacketEvent health(uint64_t sequence, float value) {
    vector<byte> payload{byte{42}, byte{9}, byte{3}};
    const auto bits = std::bit_cast<std::uint32_t>(value);
    for (int shift = 24; shift >= 0; shift -= 8) {
        payload.push_back(static_cast<byte>((bits >> shift) & 255));
    }
    payload.push_back(byte{255});
    return packet(sequence, "entity_metadata", std::move(payload));
}

inline string line(const PlayPacketEvent& event, CapturePayloadMode mode = CapturePayloadMode::Full) {
    return serialize_play_packet_event_json(event, mode) + '\n';
}

}
