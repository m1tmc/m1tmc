// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/EntityTracker.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <limits>

using m1tmc::test::require;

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

void varint(vector<byte>& output, int32_t value) {
    auto remaining = std::bit_cast<std::uint32_t>(value);
    do {
        const auto part = remaining & 0x7f;
        remaining >>= 7;
        output.push_back(static_cast<byte>(part | (remaining ? 0x80 : 0)));
    } while (remaining);
}

void floating(vector<byte>& output, float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value);
    for (int shift = 24; shift >= 0; shift -= 8) {
        output.push_back(static_cast<byte>((bits >> shift) & 255));
    }
}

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

PlayPacketEvent spawn(uint64_t sequence, int32_t type = 145) {
    vector<byte> payload{byte{42}};
    payload.insert(payload.end(), 16, byte{0});
    varint(payload, type);
    payload.insert(payload.end(), 34, byte{0});
    return packet(sequence, "spawn_entity", payload);
}

PlayPacketEvent health(uint64_t sequence, float value = 17.5f) {
    vector<byte> payload{byte{42}, byte{0}, byte{0}, byte{32}, byte{9}, byte{3}};
    floating(payload, value);
    payload.push_back(byte{255});
    return packet(sequence, "entity_metadata", payload);
}

PlayPacketEvent equipment(uint64_t sequence) {
    vector<byte> payload{byte{42}, byte{128}, byte{1}};
    varint(payload, 895);
    payload.insert(payload.end(), {byte{0}, byte{0}, byte{5}, byte{1}});
    varint(payload, 925);
    payload.insert(payload.end(), {byte{0}, byte{0}});
    return packet(sequence, "entity_equipment", payload);
}

EntityRecord current(const EntityTracker& tracker, int32_t id = 42) {
    const auto snapshot = tracker.snapshot("id:" + std::to_string(id));

    require(snapshot.entries.size() == 1, "Observation fixture must retain one open entity.");

    return snapshot.entries.front();
}

void test_metadata_and_history() {
    EntityTracker tracker;
    tracker.record(spawn(1));
    tracker.record(health(2));
    auto entity = current(tracker);

    require(entity.observations.at("Health").value == "17.5" && entity.observations.at("Health").sequence == 2 &&
            entity.observations.at("Health").packet_name == "entity_metadata",
        "Health must use type-specific metadata and retain its source.");
    require(entity.observations.at("Metadata: shared_flags").value.find("32") != string::npos && !entity.observations.contains("Food"),
        "Other observed metadata must remain visible without inventing food values.");

    auto truncated = health(3, 1);
    truncated.original.payload.pop_back();
    tracker.record(truncated);

    require(current(tracker).observations.at("Health").value == "17.5" && current(tracker).observations.at("Health").stale,
        "An incomplete metadata packet must not apply its decoded prefix or erase last-known health.");

    auto invalid = health(4, std::numeric_limits<float>::quiet_NaN());
    invalid.original.payload[3] = byte{1};
    tracker.record(invalid);

    require(current(tracker).observations.at("Metadata: shared_flags").sequence == 2 && current(tracker).observations.at("Health").sequence == 2,
        "Non-finite health must reject that metadata update before any state changes.");

    tracker.record(health(5, 0));

    require(current(tracker).observations.at("Health").value == "0" && !current(tracker).observations.at("Health").stale,
        "An explicit zero health update must restore a fresh observation.");

    const auto history = tracker.history(42);
    const auto earlier = std::ranges::find(history.entries, uint64_t{2}, &m1tmc::EntityHistoryEntry::sequence);

    require(earlier != history.entries.end() && earlier->detail.find("Health=17.5") != string::npos,
        "Historical summaries must keep the values at the event, rather than the latest lifetime value.");

    EntityTracker unknown;
    unknown.record(spawn(1, 9999));
    unknown.record(health(2));

    require(!current(unknown).observations.contains("Health") && current(unknown).observations.contains("Metadata #9"),
        "A matching metadata index without a known entity layout must remain a raw field.");

    EntityTracker variants;
    variants.record(spawn(1));
    auto variant = health(2);
    variant.original.payload.pop_back();
    variant.original.payload.insert(variant.original.payload.end(), {byte{99}, byte{30}, byte{4}, byte{255}});
    variants.record(variant);
    require(current(variants).observations.at("Health").value == "17.5" &&
            current(variants).observations.at("Metadata #99").value.find("variantId") != string::npos,
        "A registry-valued metadata entry must preserve existing health and generic observation evidence without guessing its entity-specific meaning.");

    tracker.record(packet(6, "entity_destroy", {byte{1}, byte{42}}));
    tracker.record(spawn(7));

    require(current(tracker).observations.empty(), "A new entity lifetime must not inherit the former occupant's state.");
}

void test_equipment_decoder_and_observations() {
    const auto event = equipment(1);
    const m1tmc::MinecraftPacket original{event.original.identifier, event.original.payload};
    const auto decoded = m1tmc::decode_packet_structure(original, event.original.context);

    require(decoded.status == m1tmc::StructuredDecodeStatus::Complete && decoded.consumed == original.payload.size(),
        "A continued equipment list must decode both item stacks completely.");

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

    require(entity.observations.at("Equipment: main hand").value.find("diamond_sword") != string::npos &&
            entity.observations.at("Equipment: helmet").value.find("diamond_helmet") != string::npos,
        "Equipment slots must resolve the correct version's item names.");
    require(!entity.observations.contains("Equipment: boots"), "Unobserved equipment slots must stay unknown.");

    tracker.record(packet(3, "entity_equipment", {byte{42}, byte{5}, byte{0}}));

    require(current(tracker).observations.at("Equipment: helmet").value == "empty (observed)",
        "An explicit empty stack must clear the previously observed helmet.");

    auto bad = equipment(4);
    bad.original.payload.pop_back();
    tracker.record(bad);

    require(current(tracker).observations.at("Equipment: main hand").stale && current(tracker).observations.at("Equipment: helmet").value == "empty (observed)",
        "Unreadable equipment must retain prior values and mark them stale.");

    EntityTracker legacy;
    legacy.record(packet(1, "entity_equipment", {byte{42}, byte{0}, byte{4}, byte{1}, byte{54}, byte{1}, byte{0}, byte{0}, byte{0}}, 47));

    require(current(legacy).observations.at("Equipment: helmet").value.find("diamond_helmet") != string::npos,
        "Legacy slot numbers and item IDs must not use modern mappings.");
    require(m1tmc::get_entity_item_name(316, 452) == "iron_nugget" && !m1tmc::get_entity_item_name(315, 452),
        "Item catalogs must respect protocol aliases whose entity registries are identical.");
}

void test_effects_bounds_and_source_policy() {
    EntityTracker tracker;
    tracker.record(spawn(1));
    vector<byte> effect{byte{42}, byte{0}, byte{1}};
    varint(effect, 200);
    effect.push_back(byte{3});
    tracker.record(packet(2, "entity_effect", effect));

    require(current(tracker).observations.at("Effect: Speed (#0)").value.find("200 ticks (at receipt)") != string::npos,
        "Effects must keep their observed amplifier and duration without simulating expiry.");

    tracker.record(packet(3, "remove_entity_effect", {byte{42}, byte{0}}));

    require(current(tracker).observations.at("Effect: Speed (#0)").value == "removed (observed)",
        "Explicit removals must replace the corresponding effect observation.");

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
        varint(metadata, index);
    }
    metadata.push_back(byte{255});
    bounded.record(packet(2, "entity_metadata", metadata));

    require(current(bounded).observations.size() == m1tmc::MAXIMUM_ENTITY_OBSERVATIONS && current(bounded).omitted_observations == 6,
        "Entity observation storage must remain bounded and disclose omitted fields.");

    for (const auto& definition : m1tmc::supported_protocols()) {
        require(m1tmc::get_entity_item_name(definition.version, 1).has_value(), "Every supported protocol must have an item catalog.");
    }

    require(!m1tmc::get_entity_metadata_name(47, "Zombie", 9) && m1tmc::get_entity_metadata_name(772, "zombie", 9) == "health",
        "Unavailable legacy metadata layouts must not borrow a modern health index.");
}

void test_scale_observations() {
    EntityTracker tracker;
    tracker.record(spawn(1));
    const auto floating64 = [](vector<byte>& payload, double value) {
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (int shift = 56; shift >= 0; shift -= 8) {
            payload.push_back(static_cast<byte>((bits >> shift) & 255));
        }
    };
    vector<byte> payload;
    varint(payload, 42);
    varint(payload, 1);
    varint(payload, 25);
    floating64(payload, 2);
    varint(payload, 3);
    for (int operation = 0; operation < 3; ++operation) {
        const string name = "test:scale_" + std::to_string(operation);
        varint(payload, name.size());
        for (const auto value : name) {
            payload.push_back(static_cast<byte>(value));
        }
        floating64(payload, operation == 0 ? 1 : 0.5);
        payload.push_back(static_cast<byte>(operation));
    }
    tracker.record(packet(2, "entity_update_attributes", payload));
    auto record = current(tracker);
    require(record.observations.contains("Scale") && record.observations.at("Scale").value == "6.75" && record.observations.at("Scale").sequence == 2,
        "Observed scale must apply vanilla additive, base-multiplier and total-multiplier operations while preserving packet evidence.");
    payload.pop_back();
    tracker.record(packet(3, "entity_update_attributes", payload));
    record = current(tracker);
    require(record.observations.at("Scale").stale && record.observations.at("Scale").value == "6.75",
        "Malformed attribute updates must mark retained scale stale rather than supplying fresh dimensions.");
}

}

int main() {
    try {
        test_scale_observations();
        test_metadata_and_history();
        test_equipment_decoder_and_observations();
        test_effects_bounds_and_source_policy();
        std::cout << "Entity observation tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
