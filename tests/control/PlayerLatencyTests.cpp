// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "control/ExperimentValue.hpp"
#include "research/EntityTracker.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>

namespace {

using m1tmc::EntityTracker;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::test::require;
using std::byte;
using std::vector;

void varint(vector<byte>& payload, std::int32_t value) {
    const auto bytes = m1tmc::encode_varint(value);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

std::array<byte, 16> uuid(int value = 1) {
    std::array<byte, 16> result{};
    result.back() = static_cast<byte>(value);

    return result;
}

PlayPacketEvent packet(std::uint64_t sequence, const std::string& name, vector<byte> payload, int protocol = 772) {
    PlayPacketEvent event;
    event.session_id = "latency-session";
    event.origin = m1tmc::PlayPacketOrigin::Received;
    event.protocol_generation = 4;
    event.sequence = sequence;
    event.elapsed_us = static_cast<std::int64_t>(sequence * 1000);
    event.received_at = std::chrono::steady_clock::now();
    event.original.context = {protocol, ProtocolState::Play, PacketDirection::ServerToClient};
    event.original.identifier = m1tmc::test::play_packet_identifier(protocol, PacketDirection::ServerToClient, name);
    event.original.payload = std::move(payload);

    return event;
}

PlayPacketEvent latency(std::uint64_t sequence, int milliseconds, int identity = 1, int protocol = 772) {
    vector<byte> payload{protocol >= 761 ? byte{16} : byte{2}, byte{1}};
    const auto id = uuid(identity);
    payload.insert(payload.end(), id.begin(), id.end());
    varint(payload, milliseconds);

    return packet(sequence, "player_info", std::move(payload), protocol);
}

PlayPacketEvent spawn(std::uint64_t sequence, int identity = 1, int protocol = 772) {
    vector<byte> payload{byte{42}};
    const auto id = uuid(identity);
    payload.insert(payload.end(), id.begin(), id.end());

    if (protocol == 47) {
        payload.insert(payload.end(), 16, byte{0});
        payload.push_back(byte{127});

        return packet(sequence, "named_entity_spawn", std::move(payload), protocol);
    }

    varint(payload, 124);
    payload.insert(payload.end(), 27, byte{0});
    varint(payload, 0);
    payload.insert(payload.end(), 6, byte{0});

    return packet(sequence, "spawn_entity", std::move(payload), protocol);
}

m1tmc::EntityRecord current(const EntityTracker& tracker) {
    const auto snapshot = tracker.snapshot();

    require(snapshot.entries.size() == 1, "The fixture must retain one current entity.");

    return snapshot.entries.front();
}

void association_and_lifetimes() {
    EntityTracker tracker;
    tracker.record(latency(1, 82));
    tracker.record(spawn(2));
    auto record = current(tracker);

    require(
        record.player_latency &&
        record.player_latency->milliseconds == 82 &&
        record.player_latency->sequence == 1,
        "Latency-only reports preceding a spawn must join by the observed UUID."
    );
    require(!record.name, "A latency report must not invent a player name.");

    vector<byte> combined{byte{17}, byte{1}};
    const auto identity = uuid();
    combined.insert(combined.end(), identity.begin(), identity.end());
    combined.push_back(byte{5});

    for (const char letter : std::string("Alice")) {
        combined.push_back(static_cast<byte>(letter));
    }

    combined.push_back(byte{0});
    combined.push_back(byte{44});
    tracker.record(packet(3, "player_info", combined));

    require(current(tracker).name == "Alice" && current(tracker).player_latency->milliseconds == 44, "Combined add-player and latency flags must retain both confirmed profile and latency observations.");

    tracker.record(latency(4, 34));
    record = current(tracker);

    require(record.player_latency->milliseconds == 34 && record.player_latency->sequence == 4, "Latency-only updates must refresh evidence on the matching lifetime.");

    tracker.record(latency(5, 999, 2));

    require(current(tracker).player_latency->milliseconds == 34, "Other player UUIDs must never overwrite this report.");

    const auto lifetime = record.generation;
    tracker.record(spawn(6, 3));

    require(!current(tracker).player_latency && current(tracker).generation != lifetime, "Reused numeric IDs must not inherit another UUID's latency.");
    require(tracker.history(42, lifetime).lifetimes.front().player_latency->milliseconds == 34, "Historical lifetime reports must remain inspectable.");
}

void failures_and_typed_values() {
    EntityTracker tracker;
    tracker.record(spawn(1));
    tracker.record(latency(2, 0));
    auto record = current(tracker);
    auto typed = m1tmc::experiment_entity_value(record);

    require(
        typed &&
        (*typed)["serverReportedLatency"]["available"] == true &&
        (*typed)["serverReportedLatency"]["milliseconds"] == 0,
        "A reported zero must remain a valid typed observation."
    );

    auto injected = latency(3, 99);
    injected.injected = true;
    tracker.record(injected);

    require(current(tracker).player_latency->milliseconds == 0, "Injected traffic must not fabricate server measurements.");

    auto malformed = latency(4, 100);
    malformed.original.payload.pop_back();
    tracker.record(malformed);
    record = current(tracker);

    require(record.player_latency && record.player_latency->stale, "Malformed updates must invalidate prior latency freshness.");

    typed = m1tmc::experiment_entity_value(record);

    require(
        typed &&
        (*typed)["serverReportedLatency"]["available"] == false &&
        !(*typed)["serverReportedLatency"].contains("milliseconds"),
        "Stale latency must not be exposed as an available numeric value."
    );

    tracker.record(latency(5, 61));

    require(!current(tracker).player_latency->stale, "A later complete report must restore valid evidence.");

    vector<byte> remove{byte{1}};
    const auto id = uuid();
    remove.insert(remove.end(), id.begin(), id.end());
    tracker.record(packet(6, "player_remove", remove));

    require(current(tracker).player_latency->stale, "Removing a player profile must invalidate its report.");

    tracker.record(spawn(7));

    require(!current(tracker).player_latency, "A removed profile report must not reappear on a new lifetime.");

    tracker.record(latency(8, -1));

    require(!current(tracker).player_latency, "Negative reports must not become measurements.");

    tracker.record(latency(9, 50));
    tracker.record_gap(10, "missing input");
    tracker.record(spawn(11));

    require(!current(tracker).player_latency, "Evidence gaps must clear cached UUID report association.");
}

void legacy_and_bounds() {
    EntityTracker legacy;
    legacy.record(spawn(1, 1, 47));
    legacy.record(latency(2, 73, 1, 47));

    require(current(legacy).player_latency && current(legacy).player_latency->milliseconds == 73, "Legacy update_latency actions must use the same retained observation model.");

    m1tmc::EntityTrackerLimits limits;
    limits.profiles = 2;
    EntityTracker bounded(limits);

    for (int identity = 1; identity <= 8; ++identity) {
        bounded.record(latency(identity, 20, identity));
    }

    require(bounded.snapshot().stats.profiles == 2 && bounded.snapshot().stats.evicted_profiles == 6, "Latency-only profiles must obey the existing profile memory bound.");
}

}

int main() {
    association_and_lifetimes();
    failures_and_typed_values();
    legacy_and_bounds();
    std::puts("PASS: server-reported latency UUID association, evidence, stale state, lifetimes and typed values");
}
