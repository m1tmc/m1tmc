// SPDX-License-Identifier: MPL-2.0

#include "protocol/EntityType.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/EntityTracker.hpp"
#include "research/ResearchPacketTestSupport.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <limits>

using m1tmc::test::require;
using m1tmc::test::research::append_double;
using m1tmc::test::research::append_float;
using m1tmc::test::research::append_varint;

namespace {

using m1tmc::EntityRecord;
using m1tmc::EntityTracker;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using std::byte;
using std::int32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

PlayPacketEvent packet(uint64_t sequence, string_view name, vector<byte> payload, int32_t protocol = 772) {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.elapsed_us = static_cast<std::int64_t>(sequence) * 1000;
    result.original.context = {protocol, ProtocolState::Play, PacketDirection::ServerToClient};
    const auto names = m1tmc::get_play_packet_names(result.original.context);
    const auto found = std::ranges::find(names, name);

    require(found != names.end(), "Observation fixture packet must exist.");

    result.original.identifier = static_cast<int32_t>(found - names.begin());
    result.original.payload = std::move(payload);

    return result;
}

PlayPacketEvent spawn(uint64_t sequence, int32_t type = 145, int32_t protocol = 772) {
    vector<byte> payload{byte{42}};
    payload.insert(payload.end(), 16, byte{0});
    append_varint(payload, type);
    payload.insert(payload.end(), protocol >= 773 ? 29 : 34, byte{0});

    return packet(sequence, "spawn_entity", payload, protocol);
}

PlayPacketEvent health(uint64_t sequence, float value = 17.5f) {
    vector<byte> payload{byte{42}, byte{0}, byte{0}, byte{32}, byte{9}, byte{3}};
    append_float(payload, value);
    payload.push_back(byte{255});

    return packet(sequence, "entity_metadata", payload);
}

PlayPacketEvent equipment(uint64_t sequence) {
    vector<byte> payload{byte{42}, byte{128}, byte{1}};
    append_varint(payload, 895);
    payload.insert(payload.end(), {byte{0}, byte{0}, byte{5}, byte{1}});
    append_varint(payload, 925);
    payload.insert(payload.end(), {byte{0}, byte{0}});

    return packet(sequence, "entity_equipment", payload);
}

EntityRecord current(const EntityTracker& tracker, int32_t id = 42) {
    const auto snapshot = tracker.snapshot("id:" + std::to_string(id));

    require(snapshot.entries.size() == 1, "Observation fixture must retain one open entity.");

    return snapshot.entries.front();
}

PlayPacketEvent metadata(uint64_t sequence, int32_t protocol, unsigned char index, int32_t serializer, vector<byte> value) {
    vector<byte> payload{byte{42}, static_cast<byte>(index)};
    append_varint(payload, serializer);
    payload.insert(payload.end(), value.begin(), value.end());
    payload.push_back(byte{255});

    return packet(sequence, "entity_metadata", std::move(payload), protocol);
}

struct DroppedItemFixture {
    int32_t protocol;
    int32_t entity_type;
    unsigned char metadata_index;
    int32_t serializer;
    int32_t item_id;
};

PlayPacketEvent dropped_spawn(uint64_t sequence, const DroppedItemFixture& fixture) {
    vector<byte> payload{byte{42}};

    if (fixture.protocol > 47) {
        payload.insert(payload.end(), 16, byte{0});
    }

    append_varint(payload, fixture.entity_type);
    const auto suffix = fixture.protocol <= 47 ? 18 : fixture.protocol < 759 ? 36 :
        fixture.protocol < 773                                               ? 34 : 29;
    payload.insert(payload.end(), suffix, byte{0});

    return packet(sequence, "spawn_entity", payload, fixture.protocol);
}

vector<byte> dropped_stack(const DroppedItemFixture& fixture, int32_t id, bool empty = false) {
    vector<byte> value;

    if (fixture.protocol <= 393) {
        value.push_back(static_cast<byte>(empty ? 255 : id >> 8));
        value.push_back(static_cast<byte>(empty ? 255 : id & 255));

        if (empty) {
            return value;
        }

        value.push_back(byte{3});

        if (fixture.protocol <= 340) {
            value.insert(value.end(), {byte{0}, byte{0}});
        }

        if (fixture.protocol == 5) {
            value.insert(value.end(), {byte{255}, byte{255}});
        } else {
            value.push_back(byte{0});
        }
    } else if (fixture.protocol < 766) {
        value.push_back(empty ? byte{0} : byte{1});

        if (!empty) {
            append_varint(value, id);
            value.insert(value.end(), {byte{3}, byte{0}});
        }
    } else {
        append_varint(value, empty ? 0 : 3);

        if (!empty) {
            append_varint(value, id);
            value.insert(value.end(), {byte{0}, byte{0}});
        }
    }

    return value;
}

PlayPacketEvent dropped_metadata(uint64_t sequence, const DroppedItemFixture& fixture, vector<byte> value) {
    vector<byte> payload;

    if (fixture.protocol == 5) {
        payload = {byte{0}, byte{0}, byte{0}, byte{42}};
    } else {
        payload.push_back(byte{42});
    }

    if (fixture.protocol <= 47) {
        payload.push_back(static_cast<byte>((fixture.serializer << 5) | fixture.metadata_index));
    } else {
        payload.push_back(static_cast<byte>(fixture.metadata_index));
        append_varint(payload, fixture.serializer);
    }

    payload.insert(payload.end(), value.begin(), value.end());
    payload.push_back(fixture.protocol <= 47 ? byte{127} : byte{255});

    return packet(sequence, "entity_metadata", payload, fixture.protocol);
}

void test_dropped_item_versions() {
    const DroppedItemFixture fixtures[]{
        {5, 2, 10, 5, 264},
        {47, 2, 10, 5, 264},
        {107, 2, 5, 5, 264},
        {210, 2, 6, 5, 264},
        {340, 2, 6, 5, 264},
        {393, 2, 6, 6, 476},
        {404, 2, 6, 6, 481},
        {477, 34, 7, 6, 529},
        {755, 41, 8, 6, 686},
        {764, 54, 8, 7, 764},
        {765, 55, 8, 7, 801},
        {766, 58, 8, 7, 804},
        {772, 69, 8, 7, 862},
        {775, 71, 8, 7, 899}
    };

    for (const auto& fixture : fixtures) {
        const auto context = " for protocol " + std::to_string(fixture.protocol);
        EntityTracker tracker;

        tracker.record(dropped_spawn(1, fixture));

        auto entity = current(tracker);

        require(
            entity.type_name &&
            m1tmc::is_dropped_item_type(fixture.protocol, *entity.type_name) &&
            !entity.observations.contains("Metadata: item"),
            "Dropped-item identity must not invent contents before metadata" + context
        );
        require(m1tmc::get_entity_metadata_name(fixture.protocol, *entity.type_name, fixture.metadata_index) == "item", "Dropped-item metadata must resolve the actual version's index" + context);

        const auto update = dropped_metadata(2, fixture, dropped_stack(fixture, fixture.item_id));
        const auto decoded = m1tmc::decode_packet_structure({update.original.identifier, update.original.payload}, update.original.context);

        require(decoded.status == m1tmc::StructuredDecodeStatus::Complete, "Dropped-item fixture must decode completely" + context + ": " + decoded.message);

        tracker.record(update);

        const auto observation = current(tracker).observations.at("Metadata: item");

        require(
            observation.meaning &&
            observation.meaning->label == "Dropped item" &&
            observation.meaning->value.starts_with("Diamond x3") &&
            observation.meaning->primary_identity &&
            observation.sequence == 2 &&
            observation.value.find("itemCount=3") != string::npos,
            "Decoded stack contents must use the connection's item registry and preserve raw quantity and source" + context
        );
        require(
            entity.id == 42 &&
            entity.type_id == fixture.entity_type &&
            fixture.entity_type != fixture.item_id,
            "Entity instance, entity type and item registry identifiers must remain distinct" + context
        );

        tracker.record(dropped_metadata(3, fixture, dropped_stack(fixture, 9999)));

        require(current(tracker).observations.at("Metadata: item").meaning->value.starts_with("Unknown item #9999 x3"), "Unknown item IDs must preserve the observed quantity without inventing a name" + context);

        tracker.record(dropped_metadata(4, fixture, dropped_stack(fixture, fixture.item_id, true)));

        require(current(tracker).observations.at("Metadata: item").meaning->value == "Empty (observed)", "An observed empty stack must clear earlier contents" + context);

        tracker.record(dropped_spawn(5, fixture));

        require(!current(tracker).observations.contains("Metadata: item"), "Entity ID reuse must not inherit item contents" + context);

        if (fixture.metadata_index != 8) {
            auto newer_index = fixture;
            newer_index.metadata_index = 8;

            tracker.record(dropped_metadata(6, newer_index, dropped_stack(fixture, fixture.item_id)));

            require(!current(tracker).observations.contains("Metadata: item") && !current(tracker).observations.at("Metadata #8").meaning, "A newer protocol's item index must remain uninterpreted on an older connection" + context);
        }
    }

    const DroppedItemFixture fixture{772, 69, 8, 7, 862};
    EntityTracker tracker;

    tracker.record(dropped_spawn(1, fixture));
    auto components = dropped_stack(fixture, fixture.item_id);
    components[components.size() - 2] = byte{1};
    components.insert(components.end(), {byte{3}, byte{9}});

    tracker.record(dropped_metadata(2, fixture, components));

    auto observation = current(tracker).observations.at("Metadata: item");

    require(
        observation.meaning &&
        observation.meaning->value.find("1 components") != string::npos &&
        observation.value.find("damage (3)") != string::npos &&
        observation.value.find("9") != string::npos,
        "Additional decoded components must remain in the raw observation alongside the item summary."
    );

    auto truncated = dropped_metadata(3, fixture, components);
    truncated.original.payload.pop_back();

    tracker.record(truncated);

    require(current(tracker).observations.at("Metadata: item").stale, "Partial metadata must retain prior item contents as stale evidence.");

    auto wrong_type = fixture;
    wrong_type.serializer = 13;

    tracker.record(dropped_metadata(4, wrong_type, {byte{0}}));

    require(!current(tracker).observations.at("Metadata: item").meaning, "An absent optional UUID at the item index must not be misinterpreted as an empty stack.");

    auto unknown_entity = fixture;
    unknown_entity.entity_type = 9999;

    tracker.record(dropped_spawn(5, unknown_entity));
    tracker.record(dropped_metadata(6, fixture, dropped_stack(fixture, fixture.item_id)));

    require(!current(tracker).observations.at("Metadata #8").meaning, "A slot at the same index on an unknown entity type must remain raw.");
    require(!m1tmc::get_entity_metadata_name(99999, "item", 8), "Unsupported protocol versions must not borrow item metadata indices.");

    const DroppedItemFixture legacy{5, 2, 10, 5, 264};
    auto compressed = dropped_stack(legacy, legacy.item_id);
    compressed[compressed.size() - 2] = byte{0};
    compressed.back() = byte{1};
    compressed.push_back(byte{0});
    auto encoded = dropped_metadata(7, legacy, compressed);
    const auto framed = m1tmc::decode_packet_structure({encoded.original.identifier, encoded.original.payload}, encoded.original.context);

    require(
        framed.status == m1tmc::StructuredDecodeStatus::Complete &&
        framed.consumed == encoded.original.payload.size() &&
        m1tmc::describe_packet_structure(framed, encoded.original.payload.size()).find("1 compressed NBT bytes (uninterpreted): 00") != string::npos,
        "Compressed NBT must retain its exact framed bytes as uninterpreted content rather than being mistaken for an empty tag."
    );

    compressed.erase(compressed.end() - 1);
    compressed[compressed.size() - 2] = byte{255};
    compressed.back() = byte{254};
    encoded = dropped_metadata(8, legacy, compressed);

    require(m1tmc::decode_packet_structure({encoded.original.identifier, encoded.original.payload}, encoded.original.context).status == m1tmc::StructuredDecodeStatus::Malformed, "Invalid negative compressed NBT lengths must not be accepted as absent tags.");
}

void test_additional_named_metadata() {
    for (const int32_t protocol : {772, 775}) {
        EntityTracker tracker;

        tracker.record(spawn(1, protocol == 772 ? 145 : 150, protocol));
        tracker.record(metadata(2, protocol, 1, 1, {byte{0}}));

        auto observation = current(tracker).observations.at("Metadata: air_supply");

        require(observation.meaning && observation.meaning->value == "0 ticks (observed)", "Known zero air supply must remain distinct from missing metadata.");

        tracker.record(metadata(3, protocol, 3, 8, {byte{0}}));

        observation = current(tracker).observations.at("Metadata: custom_name_visible");

        require(
            observation.meaning &&
            observation.meaning->label == "Name tag visible" &&
            observation.meaning->value == "no (observed)",
            "A named boolean must remain meaningful across supported entity layouts."
        );

        tracker.record(metadata(4, protocol, 3, 1, {byte{0}}));

        require(!current(tracker).observations.at("Metadata: custom_name_visible").meaning, "Unexpected boolean encodings must stay raw.");
    }
}

void test_metadata_interpretation() {
    EntityTracker tracker;

    tracker.record(spawn(1));

    require(!current(tracker).observations.contains("Metadata: shared_flags"), "Missing flags must remain unobserved.");

    tracker.record(metadata(2, 772, 0, 0, {byte{0}}));

    auto observation = current(tracker).observations.at("Metadata: shared_flags");

    require(
        observation.meaning &&
        observation.meaning->value == "none active (observed)" &&
        !observation.stale,
        "Known zero flags must be distinguished from missing observations."
    );

    tracker.record(metadata(3, 772, 0, 0, {byte{0xfd}}));

    observation = current(tracker).observations.at("Metadata: shared_flags");

    require(
        observation.meaning &&
        observation.meaning->value.find("on fire") != string::npos &&
        observation.meaning->value.find("sprinting") != string::npos &&
        observation.meaning->value.find("elytra flying") != string::npos &&
        observation.meaning->value.find("unknown bits 0x4") != string::npos,
        "Signed byte flags must expose known states and retain unknown bits."
    );
    require(observation.value.find("-3") != string::npos, "Interpreting flags must preserve the exact signed raw value.");

    tracker.record(metadata(4, 772, 8, 0, {byte{7}}));

    observation = current(tracker).observations.at("Metadata: living_entity_flags");

    require(observation.meaning && observation.meaning->value == "using item, off hand selected, riptide spin attack", "Living action flags must use masks rather than shared entity flag positions.");

    tracker.record(metadata(5, 772, 6, 1, {byte{3}}));

    require(!current(tracker).observations.at("Metadata: pose").meaning, "An integer at the pose index with the wrong serializer must remain raw.");

    tracker.record(metadata(6, 772, 10, 18, {byte{0}}));

    observation = current(tracker).observations.at("Metadata: effect_particles");

    require(
        observation.meaning &&
        observation.meaning->value.find("cannot be determined") != string::npos &&
        std::ranges::none_of(current(tracker).observations, [](const auto& entry) {
            return entry.first.starts_with("Effect:");
        }),
        "Particle metadata, including an empty particle list, must not fabricate status effects."
    );

    for (const auto& [protocol, player_type] : vector<std::pair<int32_t, int32_t>>{{764, 122}, {765, 124}, {772, 149}, {773, 151}, {774, 155}, {775, 155}, {776, 156}, {777, 159}}) {
        EntityTracker versioned;

        versioned.record(spawn(1, player_type, protocol));

        require(current(versioned).type_name == "player", "Player fixtures must use their own protocol registry.");

        const auto pose_serializer = protocol <= 765 || protocol >= 773 ? 20 : 21;

        versioned.record(metadata(2, protocol, 6, pose_serializer, {byte{15}}));

        const auto pose = current(versioned).observations.at("Metadata: pose");

        require(pose.meaning && pose.meaning->value == (protocol < 765 ? "Unknown pose 15" : "Sliding"), "Pose semantics must match protocol " + std::to_string(protocol) + "; observed " + (pose.meaning ? pose.meaning->value : pose.value));

        const unsigned char absorption_index = protocol >= 773 ? 17 : 15;
        const unsigned char skin_index = protocol >= 773 ? 16 : 17;

        require(
            m1tmc::get_entity_metadata_name(protocol, "player", absorption_index) == "player_absorption" &&
            m1tmc::get_entity_metadata_name(protocol, "player", skin_index) == "player_mode_customisation",
            "Player metadata fixtures must follow version-specific index changes."
        );

        vector<byte> amount;
        append_float(amount, 0);

        versioned.record(metadata(3, protocol, absorption_index, 3, amount));

        const auto absorption = current(versioned).observations.at("Metadata: player_absorption");

        require(
            absorption.meaning &&
            absorption.meaning->value == "0 health points" &&
            absorption.value == "0",
            "Explicit zero absorption must remain an observed value."
        );

        versioned.record(metadata(4, protocol, skin_index, 0, {byte{0xc1}}));

        const auto skin = current(versioned).observations.at("Metadata: player_mode_customisation");

        require(skin.meaning && skin.meaning->value == "cape, hat, unknown bits 0x80", "Skin parts must use their own bitmask and preserve unknown bits.");
    }
}

void test_effect_interpretation() {
    EntityTracker tracker;

    tracker.record(spawn(1));
    tracker.record(packet(2, "entity_effect", {byte{42}, byte{0}, byte{0}, byte{0}, byte{0x8f}}));

    auto effect = current(tracker).observations.at("Effect: Speed (#0)");

    require(
        effect.meaning &&
        effect.meaning->value.find("Level 1 | 0 ticks (at receipt)") != string::npos &&
        effect.meaning->value.find("ambient, particles shown, icon shown, keep fading, unknown bits 0x80") != string::npos &&
        effect.value.find("flags 143") != string::npos,
        "Effects must display one-based levels, explicit zero duration, versioned flags and raw evidence."
    );

    vector<byte> infinite{byte{42}, byte{0}, byte{1}};
    append_varint(infinite, -1);
    infinite.push_back(byte{0});

    tracker.record(packet(3, "entity_effect", infinite));

    effect = current(tracker).observations.at("Effect: Speed (#0)");

    require(
        effect.sequence == 3 &&
        effect.meaning &&
        effect.meaning->value.find("Level 2 | infinite (at receipt)") != string::npos,
        "A replacement effect must replace the earlier amplifier and duration in the same lifetime."
    );

    tracker.record(packet(4, "remove_entity_effect", {byte{42}, byte{0}}));

    effect = current(tracker).observations.at("Effect: Speed (#0)");

    require(effect.meaning && effect.meaning->value == "Removed (observed)", "Removal must replace the effect summary rather than leave it apparently active.");

    tracker.record(packet(5, "entity_effect", {byte{42}, byte{127}, byte{0}, byte{20}, byte{0}}));

    effect = current(tracker).observations.at("Effect: #127");

    require(
        effect.meaning &&
        effect.meaning->label == "Unknown effect #127" &&
        effect.meaning->value.starts_with("Level 1"),
        "Unknown effect IDs must retain their identity and observed values without inventing names."
    );

    tracker.record(packet(6, "entity_destroy", {byte{1}, byte{42}}));

    const auto closed = tracker.snapshot({}, true).entries.front();

    require(closed.state == m1tmc::EntityState::Removed && closed.observations.contains("Effect: #127"), "Closing a lifetime must retain effect evidence within that closed lifetime.");

    tracker.record(spawn(7));

    require(current(tracker).observations.size() == 1 && current(tracker).observations.contains("Velocity"), "ID reuse must retain only the new spawn velocity without inheriting effects or interpreted metadata.");

    EntityTracker older;

    older.record(spawn(1, 122, 764));
    vector<byte> legacy{byte{42}, byte{0}, byte{255}, byte{20}, byte{8}, byte{0}};

    older.record(packet(2, "entity_effect", legacy, 764));

    effect = current(older).observations.at("Effect: Speed (#0)");

    require(
        effect.meaning &&
        effect.meaning->value.starts_with("Level 256") &&
        effect.meaning->value.find("unknown bits 0x8") != string::npos &&
        effect.meaning->value.find("keep fading") == string::npos,
        "Older signed amplifiers are unsigned levels, and later effect flag meanings must not leak into older versions."
    );
}

void test_scale_observations() {
    EntityTracker tracker;

    tracker.record(spawn(1));
    vector<byte> payload;
    append_varint(payload, 42);
    append_varint(payload, 1);
    append_varint(payload, 25);
    append_double(payload, 2);
    append_varint(payload, 3);

    for (int operation = 0; operation < 3; ++operation) {
        const string name = "test:scale_" + std::to_string(operation);
        append_varint(payload, name.size());

        for (const auto value : name) {
            payload.push_back(static_cast<byte>(value));
        }

        append_double(payload, operation == 0 ? 1 : 0.5);
        payload.push_back(static_cast<byte>(operation));
    }

    tracker.record(packet(2, "entity_update_attributes", payload));

    auto record = current(tracker);

    require(
        record.observations.contains("Scale") &&
        record.observations.at("Scale").value == "6.75" &&
        record.observations.at("Scale").sequence == 2,
        "Observed scale must apply vanilla additive, base-multiplier and total-multiplier operations while preserving packet evidence."
    );

    payload.pop_back();

    tracker.record(packet(3, "entity_update_attributes", payload));

    record = current(tracker);

    require(record.observations.at("Scale").stale && record.observations.at("Scale").value == "6.75", "Malformed attribute updates must mark retained scale stale rather than supplying fresh dimensions.");
}

void test_modern_observations() {
    struct Release {
        int protocol;
        int zombie;
        int sword;
        int scale;
    };

    for (const auto release : {
        Release{773, 147, 936, 25},
        Release{774, 150, 936, 25},
        Release{775, 150, 937, 25},
        Release{776, 151, 964, 22},
        Release{777, 154, 1050, 22}
    }) {
        const auto protocol = release.protocol;
        EntityTracker tracker;

        tracker.record(spawn(1, release.zombie, protocol));

        auto entity = current(tracker);

        require(entity.type_name == "zombie" && entity.observations.at("Velocity").value == "0 / 0 / 0", "Synthetic modern spawns must retain the release's type identity and packed zero velocity.");

        vector<byte> attributes{byte{42}, byte{2}, static_cast<byte>(release.scale)};
        append_double(attributes, 2);
        attributes.push_back(byte{0});
        attributes.push_back(byte{19});
        append_double(attributes, 40);
        attributes.push_back(byte{0});

        tracker.record(packet(2, "entity_update_attributes", attributes, protocol));

        entity = current(tracker);

        require(entity.observations.at("Scale").value == "2" && entity.observations.contains("Attribute: generic.max_health (19)"), "Modern scale IDs and independent attributes must retain their own observed evidence.");

        vector<byte> equipment_bytes{byte{42}, byte{0}, byte{1}};
        append_varint(equipment_bytes, release.sword);
        equipment_bytes.insert(equipment_bytes.end(), {byte{0}, byte{0}});

        tracker.record(packet(3, "entity_equipment", equipment_bytes, protocol));

        require(current(tracker).observations.at("Equipment: main hand").meaning->value == "Diamond Sword x1", "Equipment must resolve through each release's pinned item registry.");

        tracker.record(packet(4, "entity_velocity", {byte{42}, byte{241}, byte{255}, byte{0}, byte{0}, byte{255}, byte{255}}, protocol));

        entity = current(tracker);

        require(entity.observations.at("Velocity").value == "1 / 0 / -1" && entity.observations.at("Velocity").sequence == 4, "Nonzero packed velocity must retain decoded units and original packet provenance.");

        tracker.record(packet(5, "entity_velocity", {byte{42}, byte{241}}, protocol));

        require(current(tracker).observations.at("Velocity").stale && current(tracker).observations.at("Velocity").sequence == 4, "Truncated velocity must invalidate freshness without erasing the previous value.");

        tracker.record(packet(6, "set_passengers", {byte{42}, byte{1}, byte{43}}, protocol));

        require(
            current(tracker).observations.at("Passengers").meaning->group == m1tmc::EntityObservationGroup::Relationships &&
            !current(tracker, 43).observations.contains("Passengers"),
            "Passenger IDs belong to the observed vehicle and must not be attached to the referenced passenger."
        );

        tracker.record(packet(7, "set_passengers", {byte{42}, byte{0}}, protocol));

        require(current(tracker).observations.at("Passengers").value == "none (observed)", "An empty passenger list must explicitly replace the previous relationship evidence.");

        tracker.record(packet(8, "set_passengers", {byte{42}, byte{1}}, protocol));

        require(current(tracker).observations.at("Passengers").stale, "Malformed relationships must mark prior evidence stale.");

        vector<byte> effect{byte{42}, byte{0}, byte{1}};
        append_varint(effect, -1);
        effect.push_back(byte{15});

        tracker.record(packet(9, "entity_effect", effect, protocol));

        require(current(tracker).observations.at("Effect: Speed (#0)").meaning->value.find("infinite") != string::npos, "Verified modern effects must preserve named identity and infinite duration evidence.");

        tracker.record(packet(10, "remove_entity_effect", {byte{42}, byte{0}}, protocol));

        require(current(tracker).observations.at("Effect: Speed (#0)").value == "removed (observed)", "Explicit effect removal must replace the matching release-specific effect observation.");

        tracker.record(packet(11, "entity_status", {byte{0}, byte{0}, byte{0}, byte{42}, byte{3}}, protocol));

        require(current(tracker).observations.at("Entity status").value == "3", "Entity status must retain raw evidence without inventing a type-independent status meaning.");

        tracker.record(packet(12, "attach_entity", {byte{0}, byte{0}, byte{0}, byte{42}, byte{255}, byte{255}, byte{255}, byte{255}}, protocol));

        require(current(tracker).observations.at("Leash holder").meaning->value == "Detached (observed)", "The modern attachment sentinel must be interpreted as a leash detachment rather than a passenger vehicle.");

        attributes.pop_back();

        tracker.record(packet(13, "entity_update_attributes", attributes, protocol));

        require(current(tracker).observations.at("Scale").stale && current(tracker).observations.at("Attribute: generic.max_health (19)").stale, "An incomplete attribute list must leave both semantic scale and raw attribute summaries stale.");

        tracker.record(packet(14, "entity_destroy", {byte{1}, byte{42}}, protocol));
        tracker.record(spawn(15, 9999, protocol));

        entity = current(tracker);

        require(
            !entity.type_name &&
            entity.type_id == 9999 &&
            entity.observations.size() == 1 &&
            entity.observations.contains("Velocity"),
            "ID reuse with an unknown type must preserve raw identity without inheriting attributes, equipment or relationships."
        );

        auto connected = spawn(16, release.zombie, protocol);
        connected.origin = m1tmc::PlayPacketOrigin::Received;
        connected.session_id = "first-session";
        connected.protocol_generation = 5;

        tracker.record(connected);

        const auto previous = current(tracker).generation;
        auto reconnected = spawn(17, release.zombie, protocol);
        reconnected.origin = m1tmc::PlayPacketOrigin::Received;
        reconnected.session_id = "next-session";
        reconnected.protocol_generation = 6;

        tracker.record(reconnected);

        require(
            current(tracker).generation != previous &&
            tracker.history(42, previous).lifetimes.front().state == m1tmc::EntityState::EvidenceGap &&
            current(tracker).observations.size() == 1,
            "A new session and protocol generation must close previous lifetimes and discard their semantic state."
        );
    }
}

void test_metadata_and_history() {
    EntityTracker tracker;

    tracker.record(spawn(1));
    tracker.record(health(2));

    auto entity = current(tracker);

    require(
        entity.observations.at("Health").value == "17.5" &&
        entity.observations.at("Health").sequence == 2 &&
        entity.observations.at("Health").packet_name == "entity_metadata",
        "Health must use type-specific metadata and retain its source."
    );
    require(entity.observations.at("Metadata: shared_flags").value.find("32") != string::npos && !entity.observations.contains("Food"), "Other observed metadata must remain visible without inventing food values.");

    auto truncated = health(3, 1);
    truncated.original.payload.pop_back();

    tracker.record(truncated);

    require(current(tracker).observations.at("Health").value == "17.5" && current(tracker).observations.at("Health").stale, "An incomplete metadata packet must not apply its decoded prefix or erase last-known health.");

    auto invalid = health(4, std::numeric_limits<float>::quiet_NaN());
    invalid.original.payload[3] = byte{1};

    tracker.record(invalid);

    require(
        current(tracker).observations.at("Metadata: shared_flags").sequence == 2 &&
        current(tracker).observations.at("Health").sequence == 2,
        "Non-finite health must reject that metadata update before any state changes."
    );

    tracker.record(health(5, 0));

    require(current(tracker).observations.at("Health").value == "0" && !current(tracker).observations.at("Health").stale, "An explicit zero health update must restore a fresh observation.");

    const auto history = tracker.history(42);
    const auto earlier = std::ranges::find(history.entries, uint64_t{2}, &m1tmc::EntityHistoryEntry::sequence);

    require(earlier != history.entries.end() && earlier->detail.find("Health=17.5") != string::npos, "Historical summaries must keep the values at the event, rather than the latest lifetime value.");

    EntityTracker unknown;

    unknown.record(spawn(1, 9999));
    unknown.record(health(2));

    require(!current(unknown).observations.contains("Health") && current(unknown).observations.contains("Metadata #9"), "A matching metadata index without a known entity layout must remain a raw field.");

    EntityTracker variants;

    variants.record(spawn(1));
    auto variant = health(2);
    variant.original.payload.pop_back();
    variant.original.payload.insert(variant.original.payload.end(), {byte{99}, byte{30}, byte{4}, byte{255}});

    variants.record(variant);

    require(
        current(variants).observations.at("Health").value == "17.5" &&
        current(variants).observations.at("Metadata #99").value.find("variantId") != string::npos,
        "A registry-valued metadata entry must preserve existing health and generic observation evidence without guessing its entity-specific meaning."
    );

    tracker.record(packet(6, "entity_destroy", {byte{1}, byte{42}}));
    tracker.record(spawn(7));

    require(current(tracker).observations.size() == 1 && current(tracker).observations.contains("Velocity"), "A new entity lifetime must retain only its own spawn velocity and discard the former occupant's state.");
}

void test_equipment_decoder_and_observations() {
    const auto event = equipment(1);
    const m1tmc::MinecraftPacket original{event.original.identifier, event.original.payload};
    const auto decoded = m1tmc::decode_packet_structure(original, event.original.context);

    require(decoded.status == m1tmc::StructuredDecodeStatus::Complete && decoded.consumed == original.payload.size(), "A continued equipment list must decode both item stacks completely.");

    const auto edited = m1tmc::edit_packet_field(original, event.original.context, "equipments[0].slot=2");

    require(edited && (*edited)[1] == byte{130}, "Editing a slot must preserve its continuation bit.");

    auto bounded = m1tmc::decode_packet_structure(original, event.original.context, {.nodes = 8192, .depth = 32, .entries = 1});

    require(bounded.status == m1tmc::StructuredDecodeStatus::Partial, "Equipment inspection must obey the entry budget.");

    for (size_t size = 0; size < original.payload.size(); ++size) {
        auto payload = original.payload;
        payload.resize(size);
        const auto partial = m1tmc::decode_packet_structure({original.identifier, payload}, event.original.context);

        require(partial.status != m1tmc::StructuredDecodeStatus::Complete, "Truncated or unterminated equipment must never decode as complete.");
    }

    EntityTracker tracker;

    tracker.record(spawn(1));
    tracker.record(equipment(2));

    auto entity = current(tracker);

    require(
        entity.observations.at("Equipment: main hand").value.find("diamond_sword") != string::npos &&
        entity.observations.at("Equipment: helmet").value.find("diamond_helmet") != string::npos,
        "Equipment slots must resolve the correct version's item names."
    );
    require(
        entity.observations.at("Equipment: main hand").meaning &&
        entity.observations.at("Equipment: main hand").meaning->value == "Diamond Sword x1",
        "Equipment summaries must share the item registry and omit empty component counts."
    );
    require(!entity.observations.contains("Equipment: boots"), "Unobserved equipment slots must stay unknown.");

    tracker.record(packet(3, "entity_equipment", {byte{42}, byte{5}, byte{0}}));

    require(current(tracker).observations.at("Equipment: helmet").value == "empty (observed)", "An explicit empty stack must clear the previously observed helmet.");

    auto bad = equipment(4);
    bad.original.payload.pop_back();

    tracker.record(bad);

    require(
        current(tracker).observations.at("Equipment: main hand").stale &&
        current(tracker).observations.at("Equipment: helmet").value == "empty (observed)",
        "Unreadable equipment must retain prior values and mark them stale."
    );

    vector<byte> unknown{byte{42}, byte{0}, byte{2}};
    append_varint(unknown, 9999);
    unknown.insert(unknown.end(), {byte{0}, byte{0}});

    tracker.record(packet(5, "entity_equipment", unknown));

    const auto item = current(tracker).observations.at("Equipment: main hand");

    require(
        item.meaning &&
        item.meaning->value == "Unknown item #9999 x2" &&
        item.value.starts_with("item #9999"),
        "Unknown equipment must retain its numeric identity and observed quantity without inventing a name."
    );

    EntityTracker legacy;

    legacy.record(packet(1, "entity_equipment", {byte{42}, byte{0}, byte{4}, byte{1}, byte{54}, byte{1}, byte{0}, byte{0}, byte{0}}, 47));

    require(current(legacy).observations.at("Equipment: helmet").value.find("diamond_helmet") != string::npos, "Legacy slot numbers and item IDs must not use modern mappings.");
    require(m1tmc::get_entity_item_name(316, 452) == "iron_nugget" && !m1tmc::get_entity_item_name(315, 452), "Item catalogs must respect protocol aliases whose entity registries are identical.");
}

void test_effects_bounds_and_source_policy() {
    EntityTracker tracker;

    tracker.record(spawn(1));
    vector<byte> effect{byte{42}, byte{0}, byte{1}};
    append_varint(effect, 200);
    effect.push_back(byte{3});

    tracker.record(packet(2, "entity_effect", effect));

    require(current(tracker).observations.at("Effect: Speed (#0)").value.find("200 ticks (at receipt)") != string::npos, "Effects must keep their observed amplifier and duration without simulating expiry.");

    tracker.record(packet(3, "remove_entity_effect", {byte{42}, byte{0}}));

    require(current(tracker).observations.at("Effect: Speed (#0)").value == "removed (observed)", "Explicit removals must replace the corresponding effect observation.");

    auto injected = health(4, 2);
    injected.injected = true;

    tracker.record(injected);

    require(!current(tracker).observations.contains("Health"), "Injected packets must not create received-state observations.");

    auto delivery = health(5, 2);
    delivery.delivery = m1tmc::PlayPacketDelivery{5, true, ""};

    tracker.record(delivery);

    require(!current(tracker).observations.contains("Health"), "Socket delivery reports must not create entity state.");

    EntityTracker bounded;

    bounded.record(spawn(1, 9999));
    vector<byte> metadata{byte{42}};

    for (int32_t index = 0; index < 70; ++index) {
        metadata.push_back(static_cast<byte>(index));
        metadata.push_back(byte{1});
        append_varint(metadata, index);
    }

    metadata.push_back(byte{255});

    bounded.record(packet(2, "entity_metadata", metadata));

    require(current(bounded).observations.size() == m1tmc::MAXIMUM_ENTITY_OBSERVATIONS && current(bounded).omitted_observations == 7, "Entity observation storage must remain bounded and disclose omitted fields.");

    for (const auto& definition : m1tmc::supported_protocols()) {
        require(m1tmc::get_entity_item_name(definition.version, 1).has_value(), "Every registered protocol must resolve items through its pinned catalog.");
    }

    require(!m1tmc::get_entity_item_name(999999, 1), "Unsupported protocols must not borrow another release's item names.");

    require(!m1tmc::get_entity_metadata_name(47, "Zombie", 9) && m1tmc::get_entity_metadata_name(772, "zombie", 9) == "health", "Unavailable legacy metadata layouts must not borrow a modern health index.");
}

}

int main() {
    try {
        test_dropped_item_versions();
        test_additional_named_metadata();
        test_metadata_interpretation();
        test_effect_interpretation();
        test_scale_observations();
        test_modern_observations();
        test_metadata_and_history();
        test_equipment_decoder_and_observations();
        test_effects_bounds_and_source_policy();
        std::cout << "Entity observation tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
