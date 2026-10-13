#include "TestSupport.hpp"
#include "research/EntityTracker.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <stdexcept>

using m1tmc::test::require;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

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

void varint(vector<byte>& output, int32_t value) {
    auto remaining = std::bit_cast<std::uint32_t>(value);
    do {
        const auto part = remaining & 0x7f;
        remaining >>= 7;
        output.push_back(static_cast<byte>(part | (remaining ? 0x80 : 0)));
    } while (remaining);
}

void fixed(vector<byte>& output, uint64_t value, std::size_t count) {
    for (std::size_t index = count; index > 0; --index) {
        output.push_back(static_cast<byte>((value >> ((index - 1) * 8)) & 0xff));
    }
}

void text(vector<byte>& output, string_view value) {
    varint(output, static_cast<int32_t>(value.size()));
    for (const unsigned char character : value) {
        output.push_back(static_cast<byte>(character));
    }
}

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
    varint(payload, id);
    const auto identifier = uuid(value);
    payload.insert(payload.end(), identifier.begin(), identifier.end());
    varint(payload, type);
    for (const double coordinate : {12.5, 64.0, -10.25}) {
        fixed(payload, std::bit_cast<uint64_t>(coordinate), 8);
    }
    payload.insert(payload.end(), 3, byte{0});
    varint(payload, 0);
    payload.insert(payload.end(), 6, byte{0});
    return packet(sequence, "spawn_entity", std::move(payload));
}

PlayPacketEvent profiles(uint64_t sequence, const vector<std::pair<unsigned int, string>>& entries, int32_t protocol = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8) {
    vector<byte> payload{protocol >= 761 ? byte{1} : byte{0}};
    varint(payload, static_cast<int32_t>(entries.size()));
    for (const auto& [value, name] : entries) {
        const auto identifier = uuid(value);
        payload.insert(payload.end(), identifier.begin(), identifier.end());
        text(payload, name);
        varint(payload, 0);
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
    varint(payload, 1);
    varint(payload, id);
    return packet(sequence, "entity_destroy", std::move(payload));
}

PlayPacketEvent movement(uint64_t sequence, int32_t id) {
    vector<byte> payload;
    varint(payload, id);
    fixed(payload, 4096, 2);
    fixed(payload, 0, 2);
    fixed(payload, 0xffff, 2);
    payload.push_back(byte{1});
    return packet(sequence, "rel_entity_move", std::move(payload));
}

EntityRecord current(const EntityTracker& tracker, int32_t id) {
    const auto snapshot = tracker.snapshot(std::to_string(id));
    require(snapshot.entries.size() == 1, "Entity " + std::to_string(id) + " must have exactly one open lifetime; skipped packets: " + std::to_string(snapshot.stats.skipped_packets));
    return snapshot.entries.front();
}

void world_state(vector<byte>& payload) {
    varint(payload, 0);
    text(payload, "minecraft:overworld");
    fixed(payload, 0, 8);
    payload.insert(payload.end(), {byte{0}, byte{255}, byte{0}, byte{0}, byte{0}});
    varint(payload, 0);
    varint(payload, 63);
}

void test_identity_and_reuse() {
    EntityTracker tracker;
    tracker.record(profiles(1, {{1, "Alice"}}));
    tracker.record(spawn(2, 42, 1));
    const auto alice = current(tracker, 42);
    require(alice.name == "Alice" && alice.uuid == "00000000-0000-0000-0000-000000000001" && alice.type_id == 3, "Spawn UUID must resolve a preceding player profile without inferring entity types.");
    require(alice.name_source == "player_info" && alice.name_sequence == 1, "Names must retain their packet evidence.");
    tracker.record(movement(3, 42));
    require(current(tracker, 42).last_sequence == 3, "Movement must update the same lifetime.");
    auto history = tracker.history(42);
    require(history.entries.front().detail.find("dX=4096") != string::npos && history.entries.back().detail.find("x=12.5") != string::npos, "History must expose decoded movement values without inventing accumulated coordinates.");
    tracker.record(remove(4, 42));
    require(tracker.snapshot().matches == 0 && tracker.history(42).lifetimes.front().state == EntityState::Removed, "Despawn must close the lifetime while retaining history.");
    tracker.record(movement(5, 42));
    const auto reference = current(tracker, 42);
    require(reference.generation != alice.generation && reference.state == EntityState::ReferenceOnly && !reference.name && !reference.uuid, "A reference after despawn must not inherit the removed entity's identity.");
    tracker.record(spawn(6, 42, 2));
    require(current(tracker, 42).generation != reference.generation && !current(tracker, 42).name, "A spawn must establish a new lifetime rather than assigning its UUID to older unresolved references.");
    require(!tracker.history(42, reference.generation).lifetimes.front().uuid && !tracker.history(42, reference.generation).entries.back().uuid, "Reference-only lifetimes and their historical events must remain unidentified.");
    tracker.record(profiles(7, {{2, "Bob"}}));
    require(current(tracker, 42).name == "Bob", "A later profile must resolve a spawned UUID.");
    history = tracker.history(42, alice.generation);
    require(history.lifetimes.size() == 1 && history.lifetimes.front().name == "Alice", "Late identity resolution must not rename a different lifetime.");
    const auto bob = current(tracker, 42);
    tracker.record(spawn(8, 42, 3));
    require(current(tracker, 42).generation != bob.generation && !current(tracker, 42).name, "A repeated spawn must begin a separate generation even without a destroy packet.");
    require(tracker.history(42, bob.generation).lifetimes.front().state == EntityState::Superseded, "An overlapping spawn must explicitly supersede the prior lifetime.");
    const auto before_profile = tracker.history(42, bob.generation).entries;
    const auto early = std::ranges::find_if(before_profile, [](const auto& entry) { return entry.sequence == 6; });
    require(early != before_profile.end() && !early->name, "Historical name snapshots must preserve what was known at the time.");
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
    varint(payload, 0);
    varint(payload, 1);
    payload.push_back(byte{0});
    tracker.record(packet(4, "use_entity", payload, PacketDirection::ClientToServer));
    require(tracker.history(0).entries.front().direction == PacketDirection::ClientToServer && tracker.history(0).entries.front().packet_name == "use_entity", "Client interactions must join the matching entity history, including ID zero.");
    payload.clear();
    varint(payload, 0);
    varint(payload, 2);
    varint(payload, 9);
    varint(payload, 10);
    tracker.record(packet(5, "set_passengers", payload));
    require(current(tracker, 9).state == EntityState::ReferenceOnly && current(tracker, 10).state == EntityState::ReferenceOnly, "Passenger references must be tracked without fabricating spawns.");
    payload.clear();
    fixed(payload, 0, 4);
    fixed(payload, 0xffffffff, 4);
    tracker.record(packet(6, "attach_entity", payload));
    require(tracker.snapshot().matches == 3, "Negative relationship sentinels must not become entity IDs.");
    tracker.record(profiles(7, {{1, "First"}, {4, string(65, 'A')}}));
    require(current(tracker, 0).name == "Alice" && tracker.snapshot().stats.skipped_packets == 1, "Invalid profile batches must not partially rename entities.");
    auto combined = profiles(8, {{1, "NewName"}});
    combined.original.payload.front() = byte{0x11};
    varint(combined.original.payload, 25);
    tracker.record(combined);
    require(current(tracker, 0).name == "NewName", "Combined player-info actions must retain correct conditional offsets.");
    auto no_add = packet(9, "player_info", {byte{0x10}, byte{1}});
    no_add.original.payload.insert(no_add.original.payload.end(), identifier.begin(), identifier.end());
    varint(no_add.original.payload, 100);
    tracker.record(no_add);
    require(current(tracker, 0).name == "NewName", "Latency-only profile updates must not invent or erase names.");
    auto every_action = packet(10, "player_info", {byte{255}, byte{1}});
    auto& full = every_action.original.payload;
    full.insert(full.end(), identifier.begin(), identifier.end());
    text(full, "FullProfile");
    varint(full, 1);
    text(full, "textures");
    text(full, string(100, 'A'));
    full.push_back(byte{0});
    full.push_back(byte{0});
    for (const int value : {0, 1, 25}) {
        varint(full, value);
    }
    full.push_back(byte{0});
    varint(full, 0);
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
    fixed(login, 17, 4);
    login.push_back(byte{0});
    varint(login, 1);
    text(login, "minecraft:overworld");
    for (const int value : {20, 10, 10}) {
        varint(login, value);
    }
    login.insert(login.end(), {byte{0}, byte{1}, byte{0}});
    world_state(login);
    login.push_back(byte{1});
    tracker.record(packet(1, "login", login));
    const auto local = current(tracker, 17);
    require(local.local_player && local.name == "Local" && local.name_source == "client_login", "Local identity must come from the observed Login Start and Play login ID.");
    tracker.record(profiles(2, {{5, "ServerName"}}));
    tracker.record(spawn(3, 42, 8));
    vector<byte> respawn;
    world_state(respawn);
    respawn.push_back(byte{3});
    tracker.record(packet(4, "respawn", respawn));
    const auto next_local = current(tracker, 17);
    require(next_local.generation != local.generation && next_local.world != local.world && next_local.name == "ServerName", "Respawn must start a new world lifetime while preserving observed UUID-profile associations.");
    require(tracker.snapshot().matches == 1 && tracker.history(42).lifetimes.front().state == EntityState::WorldReset, "World reset must close remote entity mappings.");
    const auto previous_remote = tracker.history(42).lifetimes.front().generation;
    tracker.record(remove(5, 42));
    require(tracker.history(42, previous_remote).lifetimes.front().state == EntityState::WorldReset, "A destroy in the next world must not rewrite a lifetime from the prior world.");
    tracker.record(movement(6, 42));
    require(!current(tracker, 42).uuid && current(tracker, 42).state == EntityState::ReferenceOnly, "References after a world boundary must not inherit old identities.");
    EntityTracker other_session;
    other_session.record(spawn(1, 17, 5));
    require(!current(other_session, 17).name && !current(other_session, 17).local_player, "Identity caches must never leak across sessions.");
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
    require(tracker.snapshot().matches == 1 && tracker.snapshot().stats.skipped_packets == 4 && tracker.snapshot().stats.partial_references == 1, "Malformed packets must not mutate identity state; undecoded metadata must retain only a validated entity-ID reference.");
    require(tracker.history(5).entries.front().packet_name == "entity_metadata" && tracker.history(5).entries.front().action == "partial_reference", "Metadata with an undecoded body must be labeled as a partial reference.");
}

PlayPacketEvent named_spawn(uint64_t sequence, int32_t protocol, unsigned int value, string_view name = "Alice") {
    vector<byte> payload{byte{42}};
    if (protocol == 5) {
        text(payload, string(28, '0') + "01AB");
        text(payload, name);
        varint(payload, 0);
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

void test_versioned_profiles_and_spawns() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const int32_t protocol = definition.version;
        if (protocol == 5) {
            EntityTracker tracker;
            tracker.record(named_spawn(1, protocol, 1));
            const auto entity = current(tracker, 42);
            require(entity.name == "Alice" && entity.name_source == "named_entity_spawn" && entity.uuid == "00000000-0000-0000-0000-0000000001ab" && !entity.type_id, "Legacy inline player names and string UUIDs must retain their original spawn provenance.");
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
        require(entity.name == "Alice" && entity.uuid == "00000000-0000-0000-0000-000000000001" && !entity.type_id, "Separate player spawns must resolve observed profiles without inventing a numeric entity type.");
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
        fixed(orb, 5, 2);
        tracker.record(packet(1, "spawn_entity_experience_orb", orb, PacketDirection::ServerToClient, protocol));
        require(current(tracker, 8).state == EntityState::Spawned && !current(tracker, 8).uuid && !current(tracker, 8).type_id, "Orb spawns must establish lifetimes without inventing UUIDs or registry types.");
        vector<byte> painting{byte{9}};
        if (protocol > 47) {
            const auto identifier = uuid(3);
            painting.insert(painting.end(), identifier.begin(), identifier.end());
        }
        if (protocol < 393) {
            text(painting, "Kebab");
        } else {
            painting.push_back(byte{0});
        }
        painting.insert(painting.end(), protocol == 5 ? 16 : 9, byte{0});
        tracker.record(packet(2, "spawn_entity_painting", painting, PacketDirection::ServerToClient, protocol));
        require(current(tracker, 9).state == EntityState::Spawned && current(tracker, 9).uuid.has_value() == (protocol > 47), "Painting spawns must retain the UUID and location envelope their protocol actually sends.");
        if (protocol <= 47) {
            vector<byte> object{byte{10}, byte{3}};
            object.insert(object.end(), 18, byte{0});
            tracker.record(packet(3, "spawn_entity", object, PacketDirection::ServerToClient, protocol));
            require(current(tracker, 10).state == EntityState::Spawned && !current(tracker, 10).uuid, "Early object spawns must retain their type without requiring a UUID absent from the wire.");
        }
    }
}

void test_relationships_and_snapshot_limits() {
    EntityTracker tracker;
    vector<byte> passengers;
    varint(passengers, 42);
    varint(passengers, 3);
    for (const int32_t id : {42, 7, 7}) {
        varint(passengers, id);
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
    require(snapshot.entries.front().id == 59 && snapshot.entries.back().id == 10, "Equal packet sequences must sort newer lifetimes first.");
    require(many.snapshot("id:invalid").entries.empty(), "An invalid explicit entity ID must produce no matches.");
    require(many.snapshot("name:").matches == 0, "An empty name query must select only named entities.");

    for (uint64_t sequence = 2; sequence <= 62; ++sequence) {
        many.record(spawn(sequence, 42, 1));
    }
    const auto history = many.history(42);
    require(history.matching_lifetimes == 62 && history.lifetimes.size() == 20, "History must report all retained lifetimes while limiting its lifetime snapshot.");
    require(history.matching_events > 40 && history.entries.size() == 40, "History must disclose the full event count and return the newest forty events.");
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
    require(snapshot.stats.entities == 2 && snapshot.stats.profiles == 2 && snapshot.stats.history == 3 && snapshot.stats.evicted_entities == 1 && snapshot.stats.evicted_profiles == 1 && snapshot.stats.evicted_history == 1, "Identity, profile and history budgets must all remain bounded and report eviction.");
    require(tracker.snapshot("bOb").entries.front().name == "Bob", "Name filtering must ignore ASCII case.");
    require(tracker.snapshot("uuid:000000000003").matches == 1, "Explicit UUID filtering must resolve observed profiles.");
    EntityTracker small(EntityTrackerLimits{10, 10, 10, 1});
    small.record(spawn(1, 1, 1));
    require(small.snapshot().matches == 0 && small.snapshot().stats.skipped_packets == 1, "Oversized selected packets must not consume retention budgets.");
    EntityTracker disabled(EntityTrackerLimits{0, 0, 0, 0});
    disabled.record(spawn(1, 1, 1));
    require(disabled.snapshot().matches == 0, "Zero capacity must not retain entities.");

}

}

int main() {
    try {
        test_identity_and_reuse();
        test_profiles_and_references();
        test_world_and_local_identity();
        test_source_policy_and_validation();
        test_versioned_profiles_and_spawns();
        test_bounds();
        test_relationships_and_snapshot_limits();
        std::cout << "Entity tracker tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
