// SPDX-License-Identifier: MPL-2.0

#include "protocol/EntityType.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "research/EntityTracker.hpp"
#include "research/ResearchPacketTestSupport.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::append_big_endian;
using m1tmc::test::require;
using m1tmc::test::research::append_string;
using m1tmc::test::research::append_varint;

namespace {

using m1tmc::EntityRecord;
using m1tmc::EntityState;
using m1tmc::EntityTracker;
using m1tmc::EntityTrackerLimits;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using std::array;
using std::byte;
using std::int32_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

array<byte, 16> uuid(unsigned int value) {
    array<byte, 16> result{};
    result.back() = static_cast<byte>(value);

    return result;
}

PlayPacketEvent packet(uint64_t sequence, string_view name, vector<byte> payload, PacketDirection direction = PacketDirection::ServerToClient, int32_t protocol = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8) {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.elapsed_us = static_cast<std::int64_t>(sequence * 100);
    result.original.context = {protocol, ProtocolState::Play, direction};
    const auto names = m1tmc::get_play_packet_names(result.original.context);
    const auto found = std::ranges::find(names, name);

    require(found != names.end(), "Test packet must exist in the version registry.");

    result.original.identifier = static_cast<int32_t>(found - names.begin());
    result.original.payload = std::move(payload);

    return result;
}

PlayPacketEvent spawn(uint64_t sequence, int32_t id, unsigned int value, int32_t type = 3) {
    vector<byte> payload;
    append_varint(payload, id);
    const auto identifier = uuid(value);
    payload.insert(payload.end(), identifier.begin(), identifier.end());
    append_varint(payload, type);

    for (const double coordinate : {12.5, 64.0, -10.25}) {
        append_big_endian(payload, std::bit_cast<uint64_t>(coordinate), 8);
    }

    payload.insert(payload.end(), 3, byte{0});
    append_varint(payload, 0);
    payload.insert(payload.end(), 6, byte{0});

    return packet(sequence, "spawn_entity", std::move(payload));
}

PlayPacketEvent profiles(uint64_t sequence, const vector<std::pair<unsigned int, string>>& entries, int32_t protocol = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8) {
    vector<byte> payload{protocol >= 761 ? byte{1} : byte{0}};
    append_varint(payload, static_cast<int32_t>(entries.size()));

    for (const auto& [value, name] : entries) {
        const auto identifier = uuid(value);
        payload.insert(payload.end(), identifier.begin(), identifier.end());
        append_string(payload, name);
        append_varint(payload, 0);

        if (protocol < 761) {
            payload.insert(payload.end(), 3, byte{0});

            if (protocol == 759 || protocol == 760) {
                payload.push_back(byte{0});
            }
        }
    }

    return packet(sequence, "player_info", std::move(payload), PacketDirection::ServerToClient, protocol);
}

PlayPacketEvent remove(uint64_t sequence, int32_t id) {
    vector<byte> payload;
    append_varint(payload, 1);
    append_varint(payload, id);

    return packet(sequence, "entity_destroy", std::move(payload));
}

PlayPacketEvent movement(uint64_t sequence, int32_t id) {
    vector<byte> payload;
    append_varint(payload, id);
    append_big_endian(payload, 4096, 2);
    append_big_endian(payload, 0, 2);
    append_big_endian(payload, 0xffff, 2);
    payload.push_back(byte{1});

    return packet(sequence, "rel_entity_move", std::move(payload));
}

EntityRecord current(const EntityTracker& tracker, int32_t id) {
    const auto snapshot = tracker.snapshot(std::to_string(id));

    require(snapshot.entries.size() == 1, "Entity " + std::to_string(id) + " must have exactly one open lifetime; skipped packets: " + std::to_string(snapshot.stats.skipped_packets));

    return snapshot.entries.front();
}

PlayPacketEvent teleport(uint64_t sequence, int32_t id, double x, double y, double z, unsigned int flags = 0, bool sync = false, int32_t protocol = 772) {
    vector<byte> payload;
    append_varint(payload, id);

    if (sync && protocol == 777) {
        append_varint(payload, 0);
    }

    for (const double coordinate : {x, y, z}) {
        if (protocol <= 47) {
            append_big_endian(payload, static_cast<uint64_t>(static_cast<std::int64_t>(coordinate * 32)), 4);
        } else {
            append_big_endian(payload, std::bit_cast<uint64_t>(coordinate), 8);
        }
    }

    if (protocol >= 768) {
        payload.insert(payload.end(), sync && protocol == 777 ? 8 : 32, byte{0});

        if (!sync) {
            append_big_endian(payload, flags, 4);
        }
    } else {
        payload.insert(payload.end(), 2, byte{0});
    }

    payload.push_back(byte{1});

    return packet(sequence, sync ? "sync_entity_position" : "entity_teleport", std::move(payload), PacketDirection::ServerToClient, protocol);
}

void world_state(vector<byte>& payload) {
    append_varint(payload, 0);
    append_string(payload, "minecraft:overworld");
    append_big_endian(payload, 0, 8);
    payload.insert(payload.end(), {byte{0}, byte{255}, byte{0}, byte{0}, byte{0}});
    append_varint(payload, 0);
    append_varint(payload, 63);
}

PlayPacketEvent named_spawn(uint64_t sequence, int32_t protocol, unsigned int value, string_view name = "Alice") {
    vector<byte> payload{byte{42}};

    if (protocol <= 5) {
        append_string(payload, string(28, '0') + "01AB");
        append_string(payload, name);

        if (protocol == 5) {
            append_varint(payload, 0);
        }
    } else {
        const auto identifier = uuid(value);
        payload.insert(payload.end(), identifier.begin(), identifier.end());
    }

    payload.insert(payload.end(), protocol <= 47 ? 12 : 24, byte{0});
    payload.insert(payload.end(), 2, byte{0});

    if (protocol <= 47) {
        payload.insert(payload.end(), 2, byte{0});
    }

    if (protocol < 573) {
        payload.push_back(protocol <= 47 ? byte{127} : byte{255});
    }

    auto event = packet(sequence, "named_entity_spawn", std::move(payload), PacketDirection::ServerToClient, protocol);
    const auto decoded = m1tmc::decode_packet_structure({event.original.identifier, event.original.payload}, event.original.context);

    require(decoded.status == m1tmc::StructuredDecodeStatus::Complete, "Player-spawn fixture for protocol " + std::to_string(protocol) + " must decode completely: " + decoded.message);

    return event;
}

void test_spatial_evidence() {
    EntityTracker tracker({.history = 0});
    auto batch = tracker.record_spatial(spawn(1, 42, 1));

    require(
        batch &&
        batch->changes.size() == 1 &&
        batch->changes.front().position &&
        batch->changes.front().position->x == 12.5,
        "Spatial evidence must reuse the decoded spawn even when history is disabled."
    );
    require(batch->changes.front().reliable_lifetime, "Spawn evidence must explicitly qualify the tracked lifetime.");

    const auto lifetime = batch->changes.front().lifetime;
    batch = tracker.record_spatial(movement(2, 42));

    require(
        batch &&
        batch->changes.size() == 1 &&
        batch->changes.front().lifetime == lifetime &&
        batch->changes.front().position->x == 13.5,
        "Relative spatial evidence must contain the actual accumulated coordinate."
    );

    auto broken = movement(3, 42);
    broken.original.payload.resize(2);
    batch = tracker.record_spatial(broken);

    require(batch && !batch->changes.front().position, "Malformed movement must explicitly invalidate membership evidence.");

    batch = tracker.record_spatial(teleport(4, 42, 3, 64, -1));

    require(batch && batch->changes.front().position->x == 3, "A complete absolute position can establish a fresh baseline after a gap.");

    batch = tracker.record_spatial(remove(5, 42));

    require(
        batch &&
        !batch->changes.front().position &&
        !batch->changes.front().reliable_lifetime,
        "Removal must invalidate both position and reliable lifetime evidence."
    );

    batch = tracker.record_spatial(spawn(6, 42, 2));

    require(batch && batch->changes.front().lifetime != lifetime, "Reused entity IDs need distinct spatial lifetimes.");

    EntityTracker referenced;
    const auto reference = referenced.record_spatial(teleport(1, 99, 1, 2, 3));

    require(
        reference &&
        !reference->changes.empty() &&
        reference->changes.front().position &&
        !reference->changes.front().reliable_lifetime,
        "A reference-only absolute position must not pretend that a spawned entity lifetime was observed."
    );
    require(!tracker.record_spatial(packet(7, "held_item_slot", {byte{0}}, PacketDirection::ServerToClient)), "Unrelated packets must not allocate retained spatial batches.");
}

void test_identity_and_reuse() {
    EntityTracker tracker;

    tracker.record(profiles(1, {{1, "Alice"}}));
    tracker.record(spawn(2, 42, 1));

    const auto alice = current(tracker, 42);

    require(
        alice.name == "Alice" &&
        alice.uuid == "00000000-0000-0000-0000-000000000001" &&
        alice.type_id == 3,
        "Spawn UUID must resolve a preceding player profile without inferring entity types."
    );
    require(alice.name_source == "player_info" && alice.name_sequence == 1, "Names must retain their packet evidence.");

    tracker.record(movement(3, 42));

    require(current(tracker, 42).last_sequence == 3, "Movement must update the same lifetime.");

    auto history = tracker.history(42);

    require(history.entries.front().detail.find("dX=4096") != string::npos && history.entries.back().detail.find("x=12.5") != string::npos, "History must expose decoded movement values without inventing accumulated coordinates.");

    tracker.record(remove(4, 42));

    require(tracker.snapshot().matches == 0 && tracker.history(42).lifetimes.front().state == EntityState::Removed, "Despawn must close the lifetime while retaining history.");

    tracker.record(movement(5, 42));

    const auto reference = current(tracker, 42);

    require(
        reference.generation != alice.generation &&
        reference.state == EntityState::ReferenceOnly &&
        !reference.name &&
        !reference.uuid,
        "A reference after despawn must not inherit the removed entity's identity."
    );

    tracker.record(spawn(6, 42, 2));

    require(current(tracker, 42).generation != reference.generation && !current(tracker, 42).name, "A spawn must establish a new lifetime rather than assigning its UUID to older unresolved references.");
    require(
        !tracker.history(42, reference.generation).lifetimes.front().uuid &&
        !tracker.history(42, reference.generation).entries.back().uuid,
        "Reference-only lifetimes and their historical events must remain unidentified."
    );

    tracker.record(profiles(7, {{2, "Bob"}}));

    require(current(tracker, 42).name == "Bob", "A later profile must resolve a spawned UUID.");

    history = tracker.history(42, alice.generation);

    require(history.lifetimes.size() == 1 && history.lifetimes.front().name == "Alice", "Late identity resolution must not rename a different lifetime.");

    const auto bob = current(tracker, 42);

    tracker.record(spawn(8, 42, 3));

    require(current(tracker, 42).generation != bob.generation && !current(tracker, 42).name, "A repeated spawn must begin a separate generation even without a destroy packet.");
    require(tracker.history(42, bob.generation).lifetimes.front().state == EntityState::Superseded, "An overlapping spawn must explicitly supersede the prior lifetime.");

    const auto before_profile = tracker.history(42, bob.generation).entries;
    const auto early = std::ranges::find_if(before_profile, [](const auto& entry) {
        return entry.sequence == 6;
    });

    require(early != before_profile.end() && !early->name, "Historical name snapshots must preserve what was known at the time.");
}

void test_types_and_positions() {
    require(m1tmc::get_entity_type_name(772, 145) == "zombie" && m1tmc::get_entity_type_name(772, 52) == "fox", "Protocol 772 must resolve zombie and fox registry IDs.");
    require(m1tmc::get_entity_type_name(773, 145) != "zombie" && m1tmc::get_entity_type_name(393, 87) == "zombie", "Entity IDs must use their own protocol registry rather than the reference version.");
    require(m1tmc::get_entity_type_name(47, 50) == "Creeper" && m1tmc::get_entity_type_name(47, 50, true) == "PrimedTnt", "Legacy mob and object ID spaces must remain separate.");
    require(
        !m1tmc::get_entity_type_name(772, 100000) &&
        !m1tmc::get_entity_type_name(772, -1) &&
        !m1tmc::get_entity_type_name(m1tmc::test::UNREGISTERED_PROTOCOL, 145),
        "Unknown registry IDs and protocols must never borrow another type name."
    );

    for (const auto& definition : m1tmc::supported_protocols()) {
        std::size_t names = 0;

        for (int32_t id = 0; id < 256; ++id) {
            names += m1tmc::get_entity_type_name(definition.version, id).has_value();
        }

        require(names >= 29, "Every registered protocol must resolve its own pinned entity names.");
    }

    EntityTracker tracker;

    tracker.record(spawn(1, 42, 1, 145));

    auto entity = current(tracker, 42);

    require(
        entity.type_name == "zombie" &&
        !entity.name &&
        entity.protocol == 772 &&
        entity.type_source == "spawn_entity" &&
        entity.type_sequence == 1,
        "Unnamed mobs must acquire a type independently of profile names, with spawn provenance."
    );
    require(
        entity.position &&
        entity.position->x == 12.5 &&
        entity.position->y == 64 &&
        entity.position->z == -10.25 &&
        entity.position->anchor_sequence == 1,
        "Complete spawns must establish absolute coordinate baselines."
    );

    tracker.record(movement(2, 42));

    entity = current(tracker, 42);

    require(
        entity.position->x == 13.5 &&
        entity.position->y == 64 &&
        entity.position->z == -10.25 - 1.0 / 4096 &&
        entity.position->relative &&
        entity.position->sequence == 2 &&
        entity.position->anchor_sequence == 1,
        "Modern relative deltas must use signed 1/4096 units and retain their absolute baseline."
    );

    tracker.record(teleport(3, 42, -2.00001, 5, 6));
    tracker.record(movement(4, 42));

    require(current(tracker, 42).position->x == -1, "A nonzero relative delta must use the protocol fixed-point baseline rounding.");

    tracker.record(teleport(5, 42, 10, 20, 30, 5));

    entity = current(tracker, 42);

    require(
        entity.position->x == 9 &&
        entity.position->y == 20 &&
        entity.position->z == 36 - 1.0 / 4096 &&
        entity.position->anchor_sequence == 3,
        "Modern teleport flags must apply relative axes independently without treating velocity fields as coordinates."
    );

    tracker.record(teleport(6, 42, 1, 2, 3, 0, true));

    require(current(tracker, 42).position->x == 1 && current(tracker, 42).position->anchor_sequence == 6, "Position sync must establish a fresh absolute baseline.");
    require(
        tracker.snapshot("ZoMbIe").matches == 1 &&
        tracker.snapshot("type:zombie").matches == 1 &&
        tracker.snapshot("name:zombie").matches == 0,
        "Type filters must be case-insensitive and remain distinct from profile-name filters."
    );

    const auto history = tracker.history(42);

    require(
        history.entries.back().type_name == "zombie" &&
        history.entries.back().position->x == 12.5 &&
        history.entries.front().position->x == 1,
        "History must retain type and position snapshots at each event rather than relabeling old events."
    );

    tracker.record(remove(7, 42));
    tracker.record(movement(8, 42));

    require(
        !current(tracker, 42).position &&
        !current(tracker, 42).type_name &&
        !current(tracker, 42).position_issue.empty(),
        "ID reuse and reference-only relative updates must not inherit a prior lifetime's coordinates or type."
    );
}

void test_modern_spawn_identification() {
    struct Registry {
        int32_t protocol;
        array<int32_t, 3> types;
    };

    for (const auto& registry : {
        Registry{773, {147, 53, 151}},
        Registry{774, {150, 54, 155}},
        Registry{775, {150, 54, 155}},
        Registry{776, {151, 54, 156}},
        Registry{777, {154, 55, 159}}
    }) {
        const auto protocol = registry.protocol;
        const auto& types = registry.types;
        EntityTracker tracker;
        const string names[]{"zombie", "fox", "player"};

        tracker.record(profiles(0, {{1, "Alice"}, {2, "Bob"}, {3, "Carol"}}, protocol));
        const string profile_names[]{"Alice", "Bob", "Carol"};
        const vector<byte> velocities[]{
            {byte{0}},
            {byte{241}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}},
            {byte{245}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}, byte{1}}
        };

        for (unsigned index = 0; index < 3; ++index) {
            vector<byte> payload{byte{42}};
            const auto identity = uuid(index + 1);
            payload.insert(payload.end(), identity.begin(), identity.end());
            append_varint(payload, types[index]);

            for (const double coordinate : {12.5, 64.0, -10.25}) {
                append_big_endian(payload, std::bit_cast<uint64_t>(coordinate), 8);
            }

            payload.insert(payload.end(), velocities[index].begin(), velocities[index].end());
            payload.insert(payload.end(), 4, byte{0});
            auto observed = packet(index * 2 + 1, "spawn_entity", payload, PacketDirection::ServerToClient, protocol);

            tracker.record(observed);

            const auto entity = current(tracker, 42);

            require(
                entity.type_name == names[index] &&
                entity.type_id == types[index] &&
                entity.name == profile_names[index] &&
                entity.name_source == "player_info" &&
                entity.state == EntityState::Spawned &&
                entity.uuid &&
                entity.uuid->ends_with(std::to_string(index + 1)) &&
                entity.position &&
                entity.position->x == 12.5 &&
                entity.position->y == 64 &&
                entity.position->z == -10.25,
                "Complete packed-velocity spawns must establish version-correct identity, UUID and absolute position."
            );
            require(
                entity.generation == index + 1 &&
                entity.observations.size() == 1 &&
                entity.observations.contains("Velocity"),
                "Reusing a numeric ID must start an independent lifetime without stale observations."
            );

            ++observed.sequence;
            observed.original.payload.pop_back();

            tracker.record(observed);

            require(current(tracker, 42).generation == entity.generation && !current(tracker, 42).position_issue.empty(), "A truncated spawn must not publish a fabricated new lifetime or leave its previous position trustworthy.");
        }

        tracker.record(teleport(20, 42, 1, 2, 3, 0, true, protocol));

        require(current(tracker, 42).position_issue.empty() && current(tracker, 42).position->x == 1, "A subsequent absolute sync must restore the existing lifetime's position evidence.");

        tracker.record(packet(21, "entity_destroy", {byte{1}, byte{42}}, PacketDirection::ServerToClient, protocol));

        require(tracker.snapshot().entries.empty() && tracker.snapshot({}, true).entries.size() == 3, "Despawn must close the current lifetime while keeping bounded earlier lifetime evidence inspectable.");
    }
}

void test_position_validation_and_recovery() {
    EntityTracker tracker;

    tracker.record(spawn(1, 42, 1));
    auto short_move = movement(2, 42);
    short_move.original.payload.pop_back();

    tracker.record(short_move);

    require(current(tracker, 42).position->sequence == 1 && !current(tracker, 42).position_issue.empty(), "Unreadable movement must preserve last-known coordinates but mark their baseline stale.");

    tracker.record(movement(3, 42));

    require(current(tracker, 42).position->sequence == 1 && current(tracker, 42).position_issue.find("sequence 2") != string::npos, "Relative movement must not silently repair a missing update or erase the missing packet's provenance.");

    tracker.record(teleport(4, 42, -1, -2, -3, 0, true));

    require(current(tracker, 42).position_issue.empty() && current(tracker, 42).position->sequence == 4, "An absolute update must restore a trustworthy baseline after a gap.");

    tracker.record(teleport(5, 42, std::numeric_limits<double>::quiet_NaN(), 1, 2));

    require(current(tracker, 42).position->sequence == 4 && !current(tracker, 42).position_issue.empty(), "Non-finite coordinates must never enter position snapshots.");

    auto injected = teleport(6, 42, 100, 100, 100);
    injected.injected = true;

    tracker.record(injected);

    require(current(tracker, 42).position->sequence == 4, "Injected position updates must not change original-observation state.");

    EntityTracker missing;

    missing.record(teleport(1, 99, 1, 2, 3, 1));

    require(!current(missing, 99).position && !current(missing, 99).position_issue.empty(), "A mixed relative teleport without a baseline must remain unknown.");

    for (const int32_t protocol : {5, 47, 107, 340, 404, 758}) {
        EntityTracker legacy;
        auto absolute = teleport(1, 42, -1.5, 64, 12.25, 0, false, protocol);

        if (protocol == 5) {
            absolute.original.payload.erase(absolute.original.payload.begin());
            vector<byte> id;
            append_big_endian(id, 42, 4);
            absolute.original.payload.insert(absolute.original.payload.begin(), id.begin(), id.end());
            absolute.original.payload.pop_back();
        }

        legacy.record(absolute);

        require(
            current(legacy, 42).position &&
            current(legacy, 42).position->x == -1.5 &&
            current(legacy, 42).position->z == 12.25,
            "Legacy fixed-point and modern double teleports must normalize to the same coordinates."
        );

        vector<byte> delta;

        if (protocol == 5) {
            append_big_endian(delta, 42, 4);
        } else {
            append_varint(delta, 42);
        }

        const std::size_t width = protocol <= 47 ? 1 : 2;
        append_big_endian(delta, protocol <= 47 ? 32 : 4096, width);
        append_big_endian(delta, 0, width);
        append_big_endian(delta, 0xffff, width);

        if (protocol != 5) {
            delta.push_back(byte{1});
        }

        legacy.record(packet(2, "rel_entity_move", delta, PacketDirection::ServerToClient, protocol));

        require(current(legacy, 42).position->x == -0.5 && current(legacy, 42).position->z == 12.25 - (protocol <= 47 ? 1.0 / 32 : 1.0 / 4096), "Legacy byte and modern short deltas must retain their version-specific scale and sign.");
    }
}

void test_profiles_and_references() {
    EntityTracker tracker;

    tracker.record(spawn(1, 0, 1));
    tracker.record(profiles(2, {{1, "Alice"}}));
    vector<byte> payload{byte{1}};
    const auto identifier = uuid(1);
    payload.insert(payload.end(), identifier.begin(), identifier.end());

    tracker.record(packet(3, "player_remove", payload));

    require(current(tracker, 0).state == EntityState::Spawned && current(tracker, 0).name == "Alice", "Profile removal must not be treated as entity destruction.");
    require(tracker.history(0).entries.front().action == "profile_removed", "Profile removal must remain visible as separate evidence.");

    payload.clear();
    append_varint(payload, 0);
    append_varint(payload, 1);
    payload.push_back(byte{0});

    tracker.record(packet(4, "use_entity", payload, PacketDirection::ClientToServer));

    require(
        tracker.history(0).entries.front().direction == PacketDirection::ClientToServer &&
        tracker.history(0).entries.front().packet_name == "use_entity",
        "Client interactions must join the matching entity history, including ID zero."
    );

    payload.clear();
    append_varint(payload, 0);
    append_varint(payload, 2);
    append_varint(payload, 9);
    append_varint(payload, 10);

    tracker.record(packet(5, "set_passengers", payload));

    require(current(tracker, 9).state == EntityState::ReferenceOnly && current(tracker, 10).state == EntityState::ReferenceOnly, "Passenger references must be tracked without fabricating spawns.");

    payload.clear();
    append_big_endian(payload, 0, 4);
    append_big_endian(payload, 0xffffffff, 4);

    tracker.record(packet(6, "attach_entity", payload));

    require(tracker.snapshot().matches == 3, "Negative relationship sentinels must not become entity IDs.");

    tracker.record(profiles(7, {{1, "First"}, {4, string(65, 'A')}}));

    require(current(tracker, 0).name == "Alice" && tracker.snapshot().stats.skipped_packets == 1, "Invalid profile batches must not partially rename entities.");

    auto combined = profiles(8, {{1, "NewName"}});
    combined.original.payload.front() = byte{0x11};
    append_varint(combined.original.payload, 25);

    tracker.record(combined);

    require(current(tracker, 0).name == "NewName", "Combined player-info actions must retain correct conditional offsets.");

    auto no_add = packet(9, "player_info", {byte{0x10}, byte{1}});
    no_add.original.payload.insert(no_add.original.payload.end(), identifier.begin(), identifier.end());
    append_varint(no_add.original.payload, 100);

    tracker.record(no_add);

    require(current(tracker, 0).name == "NewName", "Latency-only profile updates must not invent or erase names.");

    auto every_action = packet(10, "player_info", {byte{255}, byte{1}});
    auto& full = every_action.original.payload;
    full.insert(full.end(), identifier.begin(), identifier.end());
    append_string(full, "FullProfile");
    append_varint(full, 1);
    append_string(full, "textures");
    append_string(full, string(100, 'A'));
    full.push_back(byte{0});
    full.push_back(byte{0});

    for (const int value : {0, 1, 25}) {
        append_varint(full, value);
    }

    full.push_back(byte{0});
    append_varint(full, 0);
    full.push_back(byte{1});

    tracker.record(every_action);

    require(current(tracker, 0).name == "FullProfile", "All profile action flags, nested properties and absent chat/display documents must decode without confusing parent scopes.");

    for (std::size_t size = 0; size < full.size(); ++size) {
        EntityTracker truncated;
        auto part = every_action;
        part.original.payload.resize(size);

        truncated.record(part);

        require(truncated.snapshot().stats.profiles == 0, "Truncated profile updates must never populate the identity cache.");
    }
}

void test_world_and_local_identity() {
    EntityTracker tracker;
    tracker.set_local_profile("Local", uuid(5));
    vector<byte> login;
    append_big_endian(login, 17, 4);
    login.push_back(byte{0});
    append_varint(login, 1);
    append_string(login, "minecraft:overworld");

    for (const int value : {20, 10, 10}) {
        append_varint(login, value);
    }

    login.insert(login.end(), {byte{0}, byte{1}, byte{0}});
    world_state(login);
    login.push_back(byte{1});

    tracker.record(packet(1, "login", login));

    const auto local = current(tracker, 17);

    require(
        local.local_player &&
        local.name == "Local" &&
        local.name_source == "client_login",
        "Local identity must come from the observed Login Start and Play login ID."
    );

    auto crowded = tracker;

    for (int32_t id = 100; id < 160; ++id) {
        crowded.record(spawn(static_cast<uint64_t>(id), id, 8));
    }

    const auto bounded = crowded.snapshot();
    const auto filtered = crowded.snapshot("id:100");

    require(
        bounded.entries.size() == 50 &&
        bounded.local_player &&
        bounded.local_player->id == 17,
        "A bounded recent entity list must retain the independent local-player distance baseline."
    );
    require(
        filtered.entries.size() == 1 &&
        filtered.local_player &&
        filtered.local_player->generation == local.generation,
        "Entity filters must not remove or retarget the local-player baseline."
    );

    tracker.record(profiles(2, {{5, "ServerName"}}));
    tracker.record(spawn(3, 42, 8));
    vector<byte> respawn;
    world_state(respawn);
    respawn.push_back(byte{3});

    tracker.record(packet(4, "respawn", respawn));

    const auto next_local = current(tracker, 17);

    require(
        next_local.generation != local.generation &&
        next_local.world != local.world &&
        next_local.name == "ServerName",
        "Respawn must start a new world lifetime while preserving observed UUID-profile associations."
    );
    require(tracker.snapshot("id:invalid", true).local_player->generation == next_local.generation, "Even a malformed filter or historical query must expose only the current world local-player baseline.");
    require(tracker.snapshot().matches == 1 && tracker.history(42).lifetimes.front().state == EntityState::WorldReset, "World reset must close remote entity mappings.");

    const auto previous_remote = tracker.history(42).lifetimes.front().generation;

    tracker.record(remove(5, 42));

    require(tracker.history(42, previous_remote).lifetimes.front().state == EntityState::WorldReset, "A destroy in the next world must not rewrite a lifetime from the prior world.");

    tracker.record(movement(6, 42));

    require(!current(tracker, 42).uuid && current(tracker, 42).state == EntityState::ReferenceOnly, "References after a world boundary must not inherit old identities.");

    EntityTracker other_session;

    other_session.record(spawn(1, 17, 5));

    require(!current(other_session, 17).name && !current(other_session, 17).local_player, "Identity caches must never leak across sessions.");
    require(
        next_local.type_name == "player" &&
        !next_local.position &&
        tracker.history(42, previous_remote).lifetimes.front().position->x == 12.5,
        "World resets must discard the local position baseline and preserve remote coordinates only in closed lifetimes."
    );

    vector<byte> client_position;

    for (const double coordinate : {10.0, 65.0, -20.0}) {
        append_big_endian(client_position, std::bit_cast<uint64_t>(coordinate), 8);
    }

    client_position.push_back(byte{1});

    tracker.record(packet(7, "position", client_position, PacketDirection::ClientToServer));

    require(
        current(tracker, 17).position &&
        current(tracker, 17).position->x == 10 &&
        current(tracker, 17).position->direction == PacketDirection::ClientToServer,
        "Local movement must retain its client-reported provenance without assigning it to a remote entity."
    );

    vector<byte> server_position{byte{1}};

    for (const double coordinate : {1.0, 70.0, -30.0}) {
        append_big_endian(server_position, std::bit_cast<uint64_t>(coordinate), 8);
    }

    server_position.insert(server_position.end(), 32, byte{0});
    append_big_endian(server_position, 1, 4);

    tracker.record(packet(8, "position", server_position));

    require(
        current(tracker, 17).position->x == 11 &&
        current(tracker, 17).position->y == 70 &&
        current(tracker, 17).position->direction == PacketDirection::ServerToClient,
        "Server corrections must honor relative axes and preserve their distinct provenance."
    );

    vector<byte> vitals;
    append_big_endian(vitals, std::bit_cast<std::uint32_t>(18.5f), 4);
    append_varint(vitals, 18);
    append_big_endian(vitals, std::bit_cast<std::uint32_t>(5.0f), 4);

    tracker.record(packet(9, "update_health", vitals));

    const auto state = current(tracker, 17).observations;

    require(
        state.at("Health").value == "18.5" &&
        state.at("Food").value == "18" &&
        state.at("Food saturation").value == "5",
        "The observed local-player ID must receive health, food and saturation without attaching vitals to remote entities."
    );
    require(!current(tracker, 42).observations.contains("Food"), "Local vitals must never populate another entity's hunger state.");

    vitals[0] = byte{127};
    vitals[1] = byte{192};

    tracker.record(packet(10, "update_health", vitals));

    require(current(tracker, 17).observations.at("Health").value == "18.5" && current(tracker, 17).observations.at("Food").stale, "Non-finite vitals must preserve prior values as stale.");
}

void test_source_policy_and_validation() {
    EntityTracker tracker;
    auto injected = spawn(1, 1, 1);
    injected.injected = true;

    tracker.record(injected);
    auto delivery = spawn(2, 2, 2);
    delivery.delivery = m1tmc::PlayPacketDelivery{1, true, ""};

    tracker.record(delivery);
    auto decision = spawn(3, 3, 3);
    decision.interception = m1tmc::PlayPacketInterception{3, "held", 1, 1};

    tracker.record(decision);
    auto version = spawn(4, 4, 4);
    version.original.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

    tracker.record(version);
    version.original.context.protocol_version = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
    version.original.context.state = ProtocolState::Configuration;

    tracker.record(version);

    require(tracker.snapshot().matches == 0, "Injection, delivery, interception and unsupported contexts must not produce entity observations.");

    auto original = spawn(5, 5, 5);

    tracker.record(original);

    require(current(tracker, 5).uuid.has_value(), "The tracker must describe received originals independently of forwarding decisions.");

    auto short_packet = spawn(6, 6, 6);
    short_packet.original.payload.pop_back();

    tracker.record(short_packet);
    auto trailing = spawn(7, 7, 7);
    trailing.original.payload.push_back(byte{0});

    tracker.record(trailing);
    tracker.record(spawn(8, -1, 8));
    tracker.record(packet(9, "entity_metadata", {byte{5}, byte{255}}));
    tracker.record(packet(10, "entity_metadata", {byte{5}, byte{0}, byte{127}}));

    require(
        tracker.snapshot().matches == 1 &&
        tracker.snapshot().stats.skipped_packets == 4 &&
        tracker.snapshot().stats.partial_references == 1,
        "Malformed packets must not mutate identity state; undecoded metadata must retain only a validated entity-ID reference."
    );
    require(
        tracker.history(5).entries.front().packet_name == "entity_metadata" &&
        tracker.history(5).entries.front().action == "partial_reference",
        "Metadata with an undecoded body must be labeled as a partial reference."
    );
}

void test_versioned_profiles_and_spawns() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const int32_t protocol = definition.version;

        if (protocol <= 5) {
            EntityTracker tracker;

            tracker.record(named_spawn(1, protocol, 1));

            const auto entity = current(tracker, 42);

            require(
                entity.name == "Alice" &&
                entity.name_source == "named_entity_spawn" &&
                entity.uuid == "00000000-0000-0000-0000-0000000001ab" &&
                !entity.type_id,
                "Legacy inline player names and string UUIDs must retain their original spawn provenance."
            );

            continue;
        }

        EntityTracker tracker;

        tracker.record(profiles(1, {{1, "Alice"}}, protocol));

        require(tracker.snapshot().stats.profiles == 1, "Every UUID-bearing player-info layout must populate the profile cache.");

        if (protocol >= 764) {
            continue;
        }

        tracker.record(named_spawn(2, protocol, 1));

        const auto entity = current(tracker, 42);

        require(
            entity.name == "Alice" &&
            entity.uuid == "00000000-0000-0000-0000-000000000001" &&
            !entity.type_id,
            "Separate player spawns must resolve observed profiles without inventing a numeric entity type."
        );

        vector<byte> removal;

        if (protocol < 761) {
            removal.push_back(byte{4});
        }

        removal.push_back(byte{1});
        const auto identifier = uuid(1);
        removal.insert(removal.end(), identifier.begin(), identifier.end());

        tracker.record(packet(3, protocol < 761 ? "player_info" : "player_remove", removal, PacketDirection::ServerToClient, protocol));

        require(current(tracker, 42).state == EntityState::Spawned && tracker.history(42).entries.front().action == "profile_removed", "Both profile removal layouts must retain evidence without inventing an entity despawn.");

        vector<byte> destroyed{byte{42}};

        if (protocol != 755) {
            destroyed.insert(destroyed.begin(), byte{1});
        }

        tracker.record(packet(4, protocol == 755 ? "destroy_entity" : "entity_destroy", destroyed, PacketDirection::ServerToClient, protocol));

        require(tracker.snapshot().matches == 0 && tracker.history(42).lifetimes.front().state == EntityState::Removed, "Single-entity and array despawns must close the correct protocol's lifetime.");

        const auto valid = named_spawn(5, protocol, 1);

        for (std::size_t size = 0; size < valid.original.payload.size(); ++size) {
            auto truncated = valid;
            truncated.original.payload.resize(size);
            EntityTracker incomplete;

            incomplete.record(truncated);

            require(incomplete.snapshot().matches == 0, "Truncated historical player spawns must never establish an identity.");
        }
    }

    for (const int32_t protocol : {5, 47, 107, 340, 573, 758, 764}) {
        EntityTracker tracker;
        vector<byte> payload{byte{7}, byte{3}};

        if (protocol > 47) {
            const auto identifier = uuid(2);
            payload.insert(payload.begin() + 1, identifier.begin(), identifier.end());
        }

        payload.insert(payload.end(), protocol <= 47 ? 12 : 24, byte{0});

        if (protocol >= 759) {
            payload.insert(payload.end(), 10, byte{0});
        } else {
            payload.insert(payload.end(), 9, byte{0});
        }

        if (protocol < 573) {
            payload.push_back(protocol <= 47 ? byte{127} : byte{255});
        }

        tracker.record(packet(1, protocol >= 759 ? "spawn_entity" : "spawn_entity_living", payload, PacketDirection::ServerToClient, protocol));

        require(current(tracker, 7).state == EntityState::Spawned && current(tracker, 7).type_id == 3, "Separate living-entity spawns must retain their own UUID and metadata layout.");
    }

    for (const int32_t protocol : {5, 47, 107, 340, 573, 758}) {
        EntityTracker tracker;
        vector<byte> orb{byte{8}};
        orb.insert(orb.end(), protocol <= 47 ? 12 : 24, byte{0});
        append_big_endian(orb, 5, 2);

        tracker.record(packet(1, "spawn_entity_experience_orb", orb, PacketDirection::ServerToClient, protocol));

        require(
            current(tracker, 8).state == EntityState::Spawned &&
            !current(tracker, 8).uuid &&
            !current(tracker, 8).type_id,
            "Orb spawns must establish lifetimes without inventing UUIDs or registry types."
        );

        vector<byte> painting{byte{9}};

        if (protocol > 47) {
            const auto identifier = uuid(3);
            painting.insert(painting.end(), identifier.begin(), identifier.end());
        }

        if (protocol < 393) {
            append_string(painting, "Kebab");
        } else {
            painting.push_back(byte{0});
        }

        painting.insert(painting.end(), protocol == 5 ? 16 : 9, byte{0});
        const auto painting_context = m1tmc::PacketContext{protocol, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto painting_id = m1tmc::test::play_packet_identifier(protocol, painting_context.direction, "spawn_entity_painting");
        const auto positioned = m1tmc::edit_packet_fields({painting_id, painting}, painting_context, {{"location.x", -3}, {"location.y", 64}, {"location.z", 7}});

        require(positioned.has_value(), "The existing painting layout must expose its validated block-coordinate encoders.");

        painting = *positioned;

        tracker.record(packet(2, "spawn_entity_painting", painting, PacketDirection::ServerToClient, protocol));

        require(current(tracker, 9).state == EntityState::Spawned && current(tracker, 9).uuid.has_value() == (protocol > 47), "Painting spawns must retain the UUID and location envelope their protocol actually sends.");
        require(
            current(tracker, 9).position &&
            current(tracker, 9).position->x == -3 &&
            current(tracker, 9).position->y == 64 &&
            current(tracker, 9).position->z == 7,
            "Painting locations must retain signed block coordinates rather than applying movement fixed-point scaling."
        );

        if (protocol <= 47) {
            vector<byte> object{byte{10}, byte{3}};
            object.insert(object.end(), 18, byte{0});

            tracker.record(packet(3, "spawn_entity", object, PacketDirection::ServerToClient, protocol));

            require(current(tracker, 10).state == EntityState::Spawned && !current(tracker, 10).uuid, "Early object spawns must retain their type without requiring a UUID absent from the wire.");
        }
    }
}

void test_bounds() {
    EntityTracker tracker(EntityTrackerLimits{2, 2, 3, 1024});

    tracker.record(profiles(1, {{1, "Alice"}, {2, "Bob"}, {3, "Charlie"}}));
    tracker.record(spawn(2, 1, 1));

    require(!current(tracker, 1).name, "An evicted profile must not be inferred from entity IDs.");

    tracker.record(spawn(3, 2, 2));
    tracker.record(spawn(4, 3, 3));
    tracker.record(movement(5, 3));

    const auto snapshot = tracker.snapshot();

    require(
        snapshot.stats.entities == 2 &&
        snapshot.stats.profiles == 2 &&
        snapshot.stats.history == 3 &&
        snapshot.stats.evicted_entities == 1 &&
        snapshot.stats.evicted_profiles == 1 &&
        snapshot.stats.evicted_history == 1,
        "Identity, profile and history budgets must all remain bounded and report eviction."
    );
    require(tracker.snapshot("bOb").entries.front().name == "Bob", "Name filtering must ignore ASCII case.");
    require(tracker.snapshot("uuid:000000000003").matches == 1, "Explicit UUID filtering must resolve observed profiles.");

    for (uint64_t sequence = 6; sequence <= 14; ++sequence) {
        tracker.record(movement(sequence, 3));
        const auto history = tracker.history(3);

        require(
            history.stats.evicted_history == sequence - 4 &&
            history.matching_events == 3 &&
            history.entries.size() == 3 &&
            history.entries[0].sequence == sequence &&
            history.entries[1].sequence == sequence - 1 &&
            history.entries[2].sequence == sequence - 2,
            "Repeated history eviction must retain the newest observations in reverse order."
        );
    }

    require(tracker.history(2).matching_events == 0, "Expired history must not be attributed to another entity.");

    EntityTracker limited_tracker(EntityTrackerLimits{10, 10, 10, 1});

    limited_tracker.record(spawn(1, 1, 1));

    require(limited_tracker.snapshot().matches == 0 && limited_tracker.snapshot().stats.skipped_packets == 1, "Oversized selected packets must not consume retention budgets.");

    EntityTracker disabled(EntityTrackerLimits{0, 0, 0, 0});

    disabled.record(spawn(1, 1, 1));

    require(disabled.snapshot().matches == 0, "Zero capacity must not retain entities.");
}

void test_observed_skin_properties() {
    const auto profile = [](uint64_t sequence, const vector<string>& values) {
        vector<byte> data{byte{1}, byte{1}};
        const auto identifier = uuid(5);
        data.insert(data.end(), identifier.begin(), identifier.end());
        append_string(data, "SkinOwner");
        append_varint(data, static_cast<int32_t>(values.size()));

        for (const auto& value : values) {
            append_string(data, "textures");
            append_string(data, value);
            data.push_back(byte{0});
        }

        return packet(sequence, "player_info", data);
    };
    EntityTracker tracker;

    tracker.record(profile(1, {"observed-base64-property"}));
    tracker.record(spawn(2, 42, 5));
    tracker.record(spawn(3, 43, 6));

    require(
        current(tracker, 42).skin &&
        current(tracker, 42).skin->value == "observed-base64-property" &&
        current(tracker, 42).skin->sequence == 1,
        "An observed profile texture must bind by UUID even when the profile arrives before spawning."
    );
    require(!current(tracker, 43).skin, "A different UUID must never inherit a cached texture property.");

    auto truncated = profile(4, {"replacement"});
    truncated.original.payload.pop_back();

    tracker.record(truncated);

    require(current(tracker, 42).skin->stale && current(tracker, 42).skin->value == "observed-base64-property", "A skipped profile update must retain prior texture data only as stale evidence.");

    tracker.record(profile(5, {"new-property"}));

    require(!current(tracker, 42).skin->stale && current(tracker, 42).skin->value == "new-property", "A complete profile update must replace prior texture evidence.");

    tracker.record(profile(6, {}));

    require(!current(tracker, 42).skin, "An explicit profile without textures must clear prior texture evidence.");

    tracker.record(profile(7, {string(m1tmc::MAXIMUM_ENTITY_TEXTURE_BYTES + 1, 'A')}));

    require(current(tracker, 42).skin->value.empty() && !current(tracker, 42).skin->issue.empty(), "Oversized properties must expose an issue without retaining the oversized value or an older skin.");

    tracker.record(profile(8, {"first", "second"}));

    require(current(tracker, 42).skin->value.empty() && current(tracker, 42).skin->issue.find("Duplicate") != string::npos, "Ambiguous duplicate texture properties must not select an arbitrary skin.");

    tracker.record(profile(9, {"final"}));
    tracker.record(spawn(10, 42, 6));

    require(!current(tracker, 42).skin && tracker.history(42).lifetimes.back().skin->value == "final", "A reused entity ID must retain the old lifetime separately without transferring its skin.");
}

void test_relationships_and_snapshot_limits() {
    EntityTracker tracker;
    vector<byte> passengers;
    append_varint(passengers, 42);
    append_varint(passengers, 3);

    for (const int32_t id : {42, 7, 7}) {
        append_varint(passengers, id);
    }

    tracker.record(packet(1, "set_passengers", passengers));

    require(tracker.snapshot().matches == 2, "Repeated relationship IDs must refer to two distinct entities.");
    require(tracker.history(42).matching_events == 1 && tracker.history(7).matching_events == 1, "One packet must contribute only one event per referenced entity.");

    EntityTracker without_history(EntityTrackerLimits{4, 0, 0, 1024});

    without_history.record(spawn(1, 42, 1));
    without_history.record(profiles(2, {{1, "Alice"}}));
    without_history.record(movement(3, 42));

    const auto alice = current(without_history, 42);

    require(alice.name == "Alice" && alice.last_sequence == 3, "Live identity and sequence updates must work when profile caching and history are disabled.");
    require(without_history.history(42).entries.empty(), "A disabled timeline must retain no events.");

    EntityTracker many;

    for (int32_t id = 0; id < 60; ++id) {
        many.record(spawn(1, id, static_cast<unsigned int>(id)));
    }

    const auto snapshot = many.snapshot();

    require(snapshot.matches == 60 && snapshot.entries.size() == 50, "A snapshot must disclose all matches while limiting its displayed entries.");
    require(many.snapshot({}, false, 1024).entries.size() == 60, "Spatial snapshots may explicitly request more than fifty retained entities.");
    require(many.snapshot({}, false, 0).entries.empty(), "Zero-sized snapshots must retain their match count without copying records.");
    require(snapshot.entries.front().id == 59 && snapshot.entries.back().id == 10, "Equal packet sequences must sort newer lifetimes first.");

    EntityTracker spatial;

    for (int32_t id = 0; id < 1100; ++id) {
        spatial.record(spawn(1, id, static_cast<unsigned int>(id)));
    }

    require(spatial.snapshot({}, false, 100000).entries.size() == 1024, "Spatial snapshot requests must stay bounded even when callers request excessive capacity.");
    require(many.snapshot("id:invalid").entries.empty(), "An invalid explicit entity ID must produce no matches.");
    require(many.snapshot("name:").matches == 0, "An empty name query must select only named entities.");

    for (uint64_t sequence = 2; sequence <= 62; ++sequence) {
        many.record(spawn(sequence, 42, 1));
    }

    const auto history = many.history(42);

    require(history.matching_lifetimes == 62 && history.lifetimes.size() == 20, "History must report all retained lifetimes while limiting its lifetime snapshot.");
    require(history.matching_events > 40 && history.entries.size() == 40, "History must disclose the full event count and return the newest forty events.");
}

}

int main() {
    try {
        test_spatial_evidence();
        test_identity_and_reuse();
        test_types_and_positions();
        test_modern_spawn_identification();
        test_position_validation_and_recovery();
        test_profiles_and_references();
        test_world_and_local_identity();
        test_source_policy_and_validation();
        test_versioned_profiles_and_spawns();
        test_bounds();
        test_observed_skin_properties();
        test_relationships_and_snapshot_limits();
        std::cout << "Entity tracker tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
