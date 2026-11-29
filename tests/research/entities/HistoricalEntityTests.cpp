// SPDX-License-Identifier: MPL-2.0

#include "WorldPovTestSupport.hpp"

#include <algorithm>
#include <cstdio>

namespace {

using namespace m1tmc;
using test::require;
using test::world::fixed;
using test::world::integer;
using test::world::text;
using Bytes = std::vector<std::byte>;

struct Release {
    int protocol;
    int player;
    int zombie;
    int sword;
    int health_serializer;
    int scale;
};

EntityRecord current(const EntityTracker& tracker, int id = 43) {
    const auto snapshot = tracker.snapshot("id:" + std::to_string(id));

    require(snapshot.entries.size() == 1, "The synthetic historical fixture must retain exactly one current lifetime.");

    return snapshot.entries.front();
}

void observe(EntityTracker& tracker, PlayPacketEvent event, std::uint64_t sequence) {
    event.sequence = sequence;
    event.received_at = std::chrono::steady_clock::now();

    tracker.record(event);
}

PlayPacketEvent packet(int protocol, const std::string& name, Bytes bytes) {
    return test::world::event(protocol, name, 0, std::move(bytes));
}

PlayPacketEvent profile(int protocol, const std::string& name, bool remove = false) {
    Bytes bytes;

    if (!remove || protocol < 761) {
        integer(bytes, remove ? 4 : protocol < 761 ? 0 : 1);
    }

    integer(bytes, 1);
    bytes.insert(bytes.end(), 16, std::byte{1});

    if (!remove) {
        text(bytes, name);
        integer(bytes, 0);

        if (protocol < 761) {
            integer(bytes, 0);
            integer(bytes, 12);
            bytes.push_back(std::byte{0});

            if (protocol >= 759) {
                bytes.push_back(std::byte{0});
            }
        }
    }

    return packet(protocol, remove && protocol >= 761 ? "player_remove" : "player_info", std::move(bytes));
}

PlayPacketEvent health(const Release& release, float value = 17.5f) {
    Bytes bytes{
        std::byte{43},
        static_cast<std::byte>(release.protocol < 210 ? 6 : release.protocol < 477 ? 7 : release.protocol < 755                          ? 8 : 9),
        static_cast<std::byte>(release.health_serializer)
    };
    fixed(bytes, std::bit_cast<std::uint32_t>(value), 4);
    bytes.push_back(std::byte{255});

    return packet(release.protocol, "entity_metadata", std::move(bytes));
}

void check_identity_and_metadata(const Release& release) {
    const auto protocol = release.protocol;

    require(
        (release.player < 0 ? !get_entity_type_name(protocol, release.player) : get_entity_type_name(protocol, release.player) == "player") &&
        get_entity_type_name(protocol, release.zombie) == (protocol < 315 ? "Zombie" : "zombie") &&
        get_entity_item_name(protocol, release.sword) == "diamond_sword",
        "Historical registry IDs must retain their exact release identities."
    );

    EntityTracker tracker;

    observe(tracker, profile(protocol, "Alice"), 1);
    observe(tracker, test::pov::spawn(protocol, 43), 2);

    auto player = current(tracker);
    const auto lifetime = player.generation;

    require(
        player.type_name == "player" &&
        player.name == "Alice" &&
        player.uuid == "01010101-0101-0101-0101-010101010101" &&
        player.position &&
        player.position_issue.empty() &&
        (release.player >= 0 || !player.type_id),
        "Separate and unified player spawns must resolve observed UUID profiles and exact positions."
    );

    observe(tracker, health(release), 3);

    player = current(tracker);

    require(player.observations.at("Health").value == "17.5" && player.observations.at("Health").serializer_id == release.health_serializer, "Health must use the release's serializer and inherited field index with provenance.");

    if (protocol >= 477) {
        observe(tracker, test::target::pose(protocol, 43, 5), 4);

        require(
            current(tracker).pose &&
            current(tracker).pose->value == 5 &&
            !current(tracker).pose->stale,
            "Historical pose serializer changes must update the existing pose model."
        );
    }

    observe(tracker, packet(protocol, "entity_metadata", {std::byte{43}, std::byte{250}, std::byte{1}, std::byte{4}, std::byte{255}}), 5);

    require(!current(tracker).observations.at("Metadata #250").meaning, "Unknown metadata indices must retain raw evidence without a guessed semantic name.");

    if (protocol >= 759) {
        const int serializer = protocol <= 760 ? 21 : protocol == 761 ? 22 :
            protocol <= 765                                           ? 23 : 25;
        Bytes global{std::byte{43}, std::byte{249}, static_cast<std::byte>(serializer), std::byte{1}};
        text(global, "minecraft:overworld");
        fixed(global, 0, 8);
        global.push_back(std::byte{255});

        observe(tracker, packet(protocol, "entity_metadata", global), 6);

        const auto observation = current(tracker).observations.at("Metadata #249");

        require(
            observation.serializer == "optional_global_pos" &&
            observation.value.find("dimensionName=") != std::string::npos &&
            observation.value.find("x=") != std::string::npos &&
            current(tracker).observations.at("Health").sequence == 3,
            "GlobalPos metadata must retain dimension/position and prior health: " + observation.serializer + " | " + observation.value + " | health sequence " + std::to_string(current(tracker).observations.at("Health").sequence)
        );
    }

    auto broken = health(release, 1);
    broken.original.payload.pop_back();

    observe(tracker, broken, 7);

    require(current(tracker).observations.at("Health").stale && current(tracker).observations.at("Health").value == "17.5", "Malformed metadata must retain stale prior values without applying a decoded prefix.");

    observe(tracker, profile(protocol, "Bob"), 8);

    require(current(tracker).name == "Bob" && player.name == "Alice", "Updated profiles must refresh the matching current UUID while retained snapshots remain immutable.");

    observe(tracker, profile(protocol, {}, true), 9);

    require(current(tracker).state == EntityState::Spawned, "Profile removal must not invent an entity despawn.");

    observe(tracker, test::pov::remove(protocol, 43), 10);
    observe(tracker, test::pov::spawn(protocol, 43, "zombie"), 11);

    const auto replacement = current(tracker);

    require(
        replacement.generation != lifetime &&
        replacement.type_id == release.zombie &&
        !replacement.observations.contains("Health") &&
        !replacement.pose &&
        tracker.history(43, lifetime).lifetimes.front().state == EntityState::Removed,
        "Reused IDs must establish independent historical entity lifetimes and discard prior metadata and pose."
    );

    observe(tracker, test::pov::move(protocol, 43, -4096, 32, 16), 12);

    require(
        current(tracker).position->x == -48.5 &&
        current(tracker).rotation.body_yaw == 45 &&
        current(tracker).rotation.pitch == 22.5 &&
        current(tracker).observations.at("On ground").value == "true",
        "Signed relative movement, byte rotations and ground state must update the same lifetime."
    );

    auto malformed_move = test::pov::move(protocol, 43);
    malformed_move.original.payload.pop_back();

    observe(tracker, malformed_move, 13);

    require(!current(tracker).position_issue.empty() && current(tracker).observations.at("On ground").stale, "A lost movement tail must invalidate position and ground freshness together.");

    observe(tracker, test::pov::teleport(protocol, 43, {12.25, 65, -10.125}, 90, 45), 14);

    require(
        current(tracker).position_issue.empty() &&
        current(tracker).position->x == 12.25 &&
        current(tracker).rotation.body_yaw == 90 &&
        current(tracker).rotation.pitch == 45,
        "Byte-angle absolute teleports and 768 flag-bearing teleports must recover position without borrowing relative rotation semantics."
    );

    auto next = test::pov::spawn(protocol, 43, "zombie");
    next.session_id = "reconnected-session";
    next.protocol_generation = 6;

    observe(tracker, next, 15);

    require(
        current(tracker).generation != replacement.generation &&
        tracker.history(43, replacement.generation).lifetimes.front().state == EntityState::EvidenceGap,
        "Reconnect and generation changes must close old lifetime ownership."
    );
}

void check_properties(const Release& release) {
    const auto protocol = release.protocol;
    EntityTracker tracker;

    observe(tracker, test::pov::spawn(protocol, 43, "zombie"), 1);
    Bytes velocity{std::byte{43}};
    fixed(velocity, 32000, 2);
    fixed(velocity, static_cast<std::uint16_t>(-8000), 2);
    fixed(velocity, 0, 2);

    observe(tracker, packet(protocol, "entity_velocity", velocity), 2);

    require(current(tracker).observations.at("Velocity").value == "4 / -1 / 0", "Historical velocity shorts use 1/8000 blocks per tick.");

    Bytes equipment{std::byte{43}, std::byte{0}};

    if (protocol <= 401) {
        fixed(equipment, release.sword, 2);
    } else {
        equipment.push_back(std::byte{1});
        integer(equipment, release.sword);
    }

    if (protocol < 766) {
        equipment.push_back(std::byte{1});

        if (protocol < 393) {
            fixed(equipment, 7, 2);
        }

        equipment.push_back(std::byte{0});
    } else {
        equipment.insert(equipment.end(), 2, std::byte{0});
    }

    observe(tracker, packet(protocol, "entity_equipment", equipment), 3);
    const auto equipment_display = protocol < 393 ? "Diamond Sword x1 | damage/data 7" : "Diamond Sword x1";

    require(current(tracker).observations.at("Equipment: main hand").meaning->value == equipment_display, "Historical NBT item stacks and component stacks must use their exact item registry.");

    Bytes attributes{std::byte{43}};
    const int count = release.scale < 0 ? 1 : 2;

    if (protocol < 755) {
        fixed(attributes, count, 4);
    } else {
        integer(attributes, count);
    }

    if (protocol < 766) {
        text(attributes, protocol < 735 ? "generic.maxHealth" : "minecraft:generic.max_health");
    } else {
        integer(attributes, protocol == 766 ? 16 : 18);
    }

    fixed(attributes, std::bit_cast<std::uint64_t>(40.0), 8);
    integer(attributes, protocol < 393 ? 1 : 0);

    if (protocol < 393) {
        attributes.insert(attributes.end(), 16, std::byte{1});
        fixed(attributes, std::bit_cast<std::uint64_t>(2.5), 8);
        attributes.push_back(std::byte{1});
    }

    if (release.scale >= 0) {
        integer(attributes, release.scale);
        fixed(attributes, std::bit_cast<std::uint64_t>(2.0), 8);
        integer(attributes, 0);
    }

    observe(tracker, packet(protocol, "entity_update_attributes", attributes), 4);

    const auto record = current(tracker);

    if (protocol < 393) {
        require(
            record.observations.at("Equipment: main hand").value.find("damage/data 7") != std::string::npos &&
            std::ranges::any_of(record.observations, [](const auto& entry) {
                return entry.first.starts_with("Attribute:") && entry.second.value.find("2.5") != std::string::npos;
            }),
            "Legacy item damage and UUID attribute modifiers must retain their exact observed values."
        );
    }

    require(std::ranges::any_of(record.observations, [](const auto& entry) {
                return entry.first.starts_with("Attribute:") && entry.second.value.find("40") != std::string::npos;
            }),
            "String and numeric attribute identities must retain bounded raw values and modifiers.");

    require(record.observations.contains("Scale") == (release.scale >= 0), "Scale must require a verified release-specific attribute layout.");

    if (release.scale >= 0) {
        require(record.observations.at("Scale").value == "2", "Scale IDs must follow the 766 and 767–768 attribute registries.");

        EntityTracker bounded;

        observe(bounded, test::pov::spawn(protocol, 43, "zombie"), 1);
        Bytes many{std::byte{43}};
        integer(many, MAXIMUM_ENTITY_OBSERVATIONS + 3);

        for (std::size_t index = 0; index < MAXIMUM_ENTITY_OBSERVATIONS + 2; ++index) {
            integer(many, 9000 + static_cast<int>(index));
            fixed(many, std::bit_cast<std::uint64_t>(1.0), 8);
            integer(many, 0);
        }

        integer(many, release.scale);
        fixed(many, std::bit_cast<std::uint64_t>(2.0), 8);
        integer(many, 0);

        observe(bounded, packet(protocol, "entity_update_attributes", many), 2);

        require(
            current(bounded).observations.at("Scale").value == "2" &&
            current(bounded).omitted_observations > 0 &&
            current(bounded).observations.size() == MAXIMUM_ENTITY_OBSERVATIONS,
            "Bounded raw attribute summaries must not crowd out the verified effective scale observation."
        );
    }

    Bytes effect{
        std::byte{43},
        static_cast<std::byte>(protocol < 764 ? 1 : 0),
        std::byte{1},
        std::byte{40},
        std::byte{3}
    };

    if (protocol >= 759 && protocol <= 765) {
        effect.push_back(std::byte{0});
    }

    observe(tracker, packet(protocol, "entity_effect", effect), 5);

    require(std::ranges::any_of(current(tracker).observations, [](const auto& entry) {
                return entry.first.starts_with("Effect: Speed") && entry.second.meaning;
            }),
            "Effect identity shifts and optional factor data must not prevent named effect evidence.");

    observe(tracker, packet(protocol, "set_passengers", {std::byte{43}, std::byte{1}, std::byte{44}}), 6);

    require(
        current(tracker).observations.at("Passengers").meaning->group == EntityObservationGroup::Relationships &&
        !current(tracker, 44).observations.contains("Passengers"),
        "Passenger evidence must belong to the observed vehicle without being copied to a referenced entity."
    );

    Bytes attachment;
    fixed(attachment, 43, 4);
    fixed(attachment, 44, 4);

    observe(tracker, packet(protocol, "attach_entity", attachment), 7);

    require(current(tracker).observations.at("Leash holder").value == "44" && !current(tracker, 44).observations.contains("Leash holder"), "Attachment packets must preserve leash ownership rather than create a vehicle relationship.");

    Bytes status;
    fixed(status, 43, 4);
    status.push_back(std::byte{2});

    observe(tracker, packet(protocol, "entity_status", status), 8);

    require(current(tracker).observations.at("Entity status").value == "2", "Entity status must retain observed evidence without a guessed event meaning.");
}

void check_common_mob_metadata(int protocol) {
    const int living = protocol < 755 ? 7 : 8;
    const int mob = living + (protocol < 573 ? 6 : 7);
    const int animal = mob + 2;
    EntityTracker tracker;
    std::uint64_t sequence = 0;
    const auto metadata = [&](int index, int serializer, Bytes value) {
        Bytes bytes{std::byte{43}, static_cast<std::byte>(index), static_cast<std::byte>(serializer)};
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.push_back(std::byte{255});

        observe(tracker, packet(protocol, "entity_metadata", std::move(bytes)), ++sequence);
    };

    for (const auto* type : {"cow", "sheep", "pig", "creeper", "skeleton", "fox", "zombie"}) {
        observe(tracker, test::pov::spawn(protocol, 43, type), ++sequence);
        Bytes value;
        fixed(value, std::bit_cast<std::uint32_t>(12.5f), 4);
        metadata(living + 1, 2, value);
        metadata(0, 0, {std::byte{0x22}});
        metadata(living, 0, {std::byte{3}});
        auto entity = current(tracker);

        require(
            entity.type_name == type &&
            entity.uuid == "01010101-0101-0101-0101-010101010101" &&
            entity.rotation.head_yaw == 52.03125 &&
            !entity.rotation.head_stale &&
            entity.rotation.head_evidence.packet_name == "spawn_entity_living" &&
            entity.rotation.head_evidence.sequence == sequence - 3 &&
            entity.observations.at("Health").value == "12.5" &&
            entity.observations.at("Metadata: shared_flags").meaning->value == "sneaking, invisible" &&
            entity.observations.at("Metadata: living_entity_flags").meaning->value == "using item, off hand selected",
            "Common mobs must use verified inherited fields and shared flags in their own lifetime."
        );
    }

    observe(tracker, test::pov::spawn(protocol, 43, "pig"), ++sequence);
    metadata(animal, 7, {std::byte{1}});
    metadata(animal + 1, 1, {std::byte{40}});

    require(
        current(tracker).observations.at("Metadata: saddle").meaning->value == "yes" &&
        current(tracker).observations.at("Metadata: boost_time").serializer == "int",
        "Historical pig saddle and boost fields must follow verified ageable inheritance."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "sheep"), ++sequence);
    metadata(animal, 0, {std::byte{0x1e}});

    require(
        current(tracker).observations.at("Metadata: wool").serializer == "byte" &&
        !current(tracker).observations.at("Metadata: wool").meaning,
        "Named packed mob metadata must preserve its value without unverified enum interpretation."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "creeper"), ++sequence);
    metadata(mob + 2, 7, {std::byte{1}});

    require(current(tracker).observations.at("Metadata: is_powered").meaning->value == "yes", "Historical creeper powered state must use its own verified metadata index.");

    observe(tracker, test::pov::spawn(protocol, 43), ++sequence);
    metadata(mob + 2, 0, {std::byte{0x41}});

    require(current(tracker).observations.at("Metadata: player_mode_customisation").meaning->value == "cape, hat", "Player skin flags must use the release-specific LivingEntity boundary.");

    observe(tracker, test::target::pose(protocol, 43, protocol < 755 ? 6 : 7), ++sequence);

    require(current(tracker).observations.at("Metadata: pose").meaning->value == "Dying", "Dying pose must not be interpreted as Long jumping before 1.17.");

    metadata(250, 99, {});

    require(current(tracker).observations.at("Metadata: pose").stale, "Unknown serializers must invalidate semantic freshness without accepting a metadata prefix.");

    auto object = test::pov::spawn(protocol, 43, "arrow", {1.125, 63.5, -2.25}, 64, 32);
    object.original.payload.resize(object.original.payload.size() - 6);
    fixed(object.original.payload, 8000, 2);
    fixed(object.original.payload, static_cast<std::uint16_t>(-16000), 2);
    fixed(object.original.payload, 4000, 2);

    observe(tracker, object, ++sequence);

    auto entity = current(tracker);

    require(
        entity.type_name == "arrow" &&
        entity.position->x == 1.125 &&
        entity.rotation.body_yaw == 90 &&
        entity.rotation.pitch == 45 &&
        entity.observations.at("Velocity").value == "1 / -2 / 0.5" &&
        !entity.observations.contains("Health"),
        "Historical object spawns must preserve their pitch/yaw ordering and establish fresh metadata ownership."
    );

    auto malformed = test::pov::remove(protocol, 43);
    malformed.original.payload.pop_back();

    observe(tracker, malformed, ++sequence);

    require(current(tracker).state == EntityState::Spawned, "Truncated singular and counted removals must not remove a valid lifetime.");

    auto unknown = object;
    Bytes identity{std::byte{43}};
    identity.insert(identity.end(), 16, std::byte{1});
    integer(identity, 9999);
    identity.insert(identity.end(), object.original.payload.begin() + 18, object.original.payload.end());
    unknown.original.payload = std::move(identity);

    observe(tracker, unknown, ++sequence);

    entity = current(tracker);

    require(
        entity.type_id == 9999 &&
        !entity.type_name &&
        entity.position->x == 1.125 &&
        entity.observations.at("Velocity").value == "1 / -2 / 0.5",
        "Unknown object types must retain exact identity and spatial evidence without an invented type name."
    );
}

void check_historical_respawn(int protocol) {
    EntityTracker tracker;
    std::array<std::byte, 16> uuid;
    uuid.fill(std::byte{1});
    tracker.set_local_profile("Local", uuid);
    const auto source = test::world::fixture(protocol);
    const auto overworld = protocol <= 578 ? "Dimension 0" : "minecraft:overworld";
    const auto nether = protocol <= 578 ? "Dimension -1" : "minecraft:the_nether";

    observe(tracker, packet(protocol, "login", test::world::payload(source, "login")), 1);

    const auto before = tracker.snapshot().local_player;

    require(
        before &&
        before->uuid == "01010101-0101-0101-0101-010101010101" &&
        before->name == "Local" &&
        tracker.snapshot().dimension == overworld,
        "Historical login must attach the session-owned local profile and dimension."
    );

    observe(tracker, test::target::movement(protocol, "position_look"), 2);
    observe(tracker, test::pov::spawn(protocol, 43, "zombie"), 3);

    const auto remote = current(tracker);

    observe(tracker, packet(protocol, "respawn", test::world::payload(source, "respawn_overworld")), 4);

    const auto after = tracker.snapshot().local_player;

    require(
        after &&
        after->generation != before->generation &&
        !after->position &&
        after->observations.empty() &&
        tracker.snapshot().dimension == overworld &&
        tracker.history(43, remote.generation).lifetimes.front().state == EntityState::WorldReset,
        "Same-dimension respawn must establish a fresh local lifetime and close remote evidence."
    );

    observe(tracker, packet(protocol, "respawn", test::world::payload(source, "respawn_nether")), 5);

    require(tracker.snapshot().dimension == nether && tracker.snapshot().local_player->generation != after->generation, "String and inline-NBT dimension families must retain the observed world identity across travel.");

    if (protocol <= 578) {
        auto end = test::world::payload(source, "respawn_overworld");
        end[3] = std::byte{1};

        observe(tracker, packet(protocol, "respawn", end), 6);

        require(tracker.snapshot().dimension == "Dimension 1", "Historical End travel must use the same numeric identity as terrain.");

        end[3] = std::byte{42};

        observe(tracker, packet(protocol, "respawn", end), 7);

        require(tracker.snapshot().dimension.empty(), "Unverified numeric dimensions must not inherit a previous world's identity.");
    }
}

void check_flattened_metadata(int protocol) {
    EntityTracker tracker;
    std::uint64_t sequence = 0;
    const auto metadata = [&](int index, int serializer, Bytes value) {
        Bytes data{std::byte{43}, static_cast<std::byte>(index), static_cast<std::byte>(serializer)};
        data.insert(data.end(), value.begin(), value.end());
        data.push_back(std::byte{255});

        observe(tracker, packet(protocol, "entity_metadata", data), ++sequence);
    };

    observe(tracker, test::pov::spawn(protocol, 43, "villager"), ++sequence);
    const int villager_data = protocol == 477 ? 15 : protocol < 573 ? 16 : 17;
    metadata(villager_data, 16, {std::byte{0}, std::byte{3}, std::byte{2}});
    auto record = current(tracker);

    require(
        record.observations.at("Metadata: villager_data").serializer == "villager_data" &&
        record.observations.at("Metadata: villager_data").value.find("villagerProfession=3") != std::string::npos &&
        !record.observations.at("Metadata: villager_data").meaning,
        "Villager data must follow the actual inherited offset while retaining unverified profession/type enums as raw values."
    );

    if (protocol == 477) {
        metadata(16, 1, {std::byte{9}});

        require(current(tracker).observations.contains("Metadata #16"), "1.14 must not borrow 1.14.1's villager inheritance.");
    } else {
        metadata(villager_data - 1, 1, {std::byte{9}});

        require(current(tracker).observations.at("Metadata: unhappy_counter").value == "9", "The later shared villager counter must retain its observed index.");
    }

    observe(tracker, test::pov::spawn(protocol, 43, "zombie_villager"), ++sequence);
    metadata(protocol < 573 ? 18 : 19, 16, {std::byte{1}, std::byte{4}, std::byte{2}});

    require(current(tracker).observations.at("Metadata: villager_data").serializer_id == 16, "Zombie villagers inherit Zombie metadata rather than the villager trading base.");

    observe(tracker, test::pov::spawn(protocol, 43, "pillager"), ++sequence);
    const int celebrating = protocol < 573 ? 14 : 15;
    metadata(celebrating, 7, {std::byte{1}});
    metadata(celebrating + 1, 7, {std::byte{1}});

    require(
        current(tracker).observations.at("Metadata: is_celebrating").meaning->value == "yes" &&
        current(tracker).observations.at("Metadata: is_charging_crossbow").meaning->value == "yes",
        "Illagers must retain Raider inheritance before their own verified fields."
    );
}

void check_legacy_metadata(int protocol) {
    const int base = protocol < 210 ? 5 : 6;
    EntityTracker tracker;
    std::uint64_t sequence = 0;

    observe(tracker, test::pov::spawn(protocol, 43, "zombie", {1.0002, 64.0002, -0.0001}), ++sequence);

    require(
        current(tracker).position->x == 1.0002 &&
        current(tracker).position->y == 64.0002 &&
        current(tracker).position->z == -0.0001,
        "Legacy absolute spawns must retain exact doubles before relative-coordinate reconstruction."
    );

    observe(tracker, test::pov::move(protocol, 43, 1), ++sequence);

    require(
        current(tracker).position->x == 4097.0 / 4096 &&
        current(tracker).position->y == 64 &&
        current(tracker).position->z == -1.0 / 4096,
        "Legacy movement floors its fixed-point baseline on every axis, including transmitted zero deltas."
    );

    const auto metadata = [&](int index, int serializer, Bytes value) {
        Bytes data{std::byte{43}, static_cast<std::byte>(index), static_cast<std::byte>(serializer)};
        data.insert(data.end(), value.begin(), value.end());
        data.push_back(std::byte{255});

        observe(tracker, packet(protocol, "entity_metadata", data), ++sequence);
    };

    for (const auto* type : {"zombie", "skeleton", "creeper", "cow", "pig", "sheep", "horse", "villager"}) {
        auto spawn = test::pov::spawn(protocol, 43, type);
        spawn.original.payload.pop_back();
        spawn.original.payload.push_back(static_cast<std::byte>(base + 1));
        spawn.original.payload.push_back(std::byte{2});
        fixed(spawn.original.payload, std::bit_cast<std::uint32_t>(14.5f), 4);
        spawn.original.payload.push_back(std::byte{255});

        observe(tracker, spawn, ++sequence);

        require(
            current(tracker).observations.at("Health").value == "14.5" &&
            current(tracker).observations.at("Health").serializer == "float" &&
            current(tracker).rotation.head_yaw == 52.03125 &&
            current(tracker).rotation.head_evidence.sequence == sequence,
            "Legacy living spawns must consume inline metadata and the independent head byte in one new lifetime."
        );
    }

    observe(tracker, test::pov::spawn(protocol, 43, "pig"), ++sequence);
    metadata(base + 7, 6, {std::byte{1}});

    require(current(tracker).observations.at("Metadata: saddle").meaning->value == "yes", "Pig saddle metadata must use the legacy boolean serializer and actual inherited offset.");

    if (protocol >= 316) {
        metadata(base + 8, 1, {std::byte{40}});

        require(!current(tracker).observations.at("Metadata #14").meaning, "The extra 1.11.1 Pig VarInt must remain raw until its semantic identity is verified.");
    }

    observe(tracker, test::pov::spawn(protocol, 43, "creeper"), ++sequence);
    metadata(base + 7, 6, {std::byte{1}});
    metadata(base + 8, 6, {std::byte{1}});

    require(
        current(tracker).observations.at("Metadata: is_powered").meaning->value == "yes" &&
        current(tracker).observations.at("Metadata: is_ignited").meaning->value == "yes",
        "Creeper state must follow Mob inheritance without borrowing later indices."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "sheep"), ++sequence);
    metadata(base + 7, 0, {std::byte{0x1e}});

    require(
        current(tracker).observations.at("Metadata: wool").serializer == "byte" &&
        !current(tracker).observations.at("Metadata: wool").meaning,
        "Packed wool values must retain their exact byte without guessed color or shearing enums."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "villager"), ++sequence);
    metadata(base + 7, 1, {std::byte{4}});

    require(
        current(tracker).observations.at("Metadata: profession").value == "4" &&
        !current(tracker).observations.at("Metadata: profession").meaning,
        "Legacy villager professions must stay numeric rather than use the newer VillagerData serializer."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "horse"), ++sequence);
    metadata(base + 9, 1, {std::byte{0x82}, std::byte{2}});

    require(
        current(tracker).observations.at("Metadata: variant").value == "258" &&
        !current(tracker).observations.at("Metadata: variant").meaning,
        "Horse variants must preserve packed numeric evidence through the 1.11 class split."
    );

    if (protocol < 315) {
        metadata(base + 8, 1, {std::byte{2}});

        require(current(tracker).observations.at("Metadata: horse_type").value == "2", "Pre-1.11 horse types belong to metadata, not fabricated entity registry IDs.");
    } else {
        metadata(base + 8, 11, {std::byte{0}});

        require(current(tracker).observations.at("Metadata: owner").serializer == "optional_uuid", "The AbstractHorse owner field must replace the old horse-type interpretation.");
    }

    observe(tracker, test::pov::spawn(protocol, 43), ++sequence);
    metadata(0, 0, {std::byte{0x12}});

    require(
        current(tracker).observations.at("Metadata: shared_flags").meaning->value.find("swimming") == std::string::npos &&
        current(tracker).observations.at("Metadata: shared_flags").meaning->value.find("unknown bits 0x10") != std::string::npos,
        "Legacy shared flags must not borrow 1.13 swimming semantics."
    );

    metadata(5, 6, {std::byte{1}});

    require(current(tracker).observations.contains("Metadata: no_gravity") == (protocol >= 210), "No Gravity must begin at 1.10 without reinterpreting 1.9's living flags.");

    metadata(base + 6, 1, {std::byte{9}});

    require(current(tracker).observations.at("Metadata: score").value == "9", "Player score must follow the actual inherited LivingEntity fields.");

    if (protocol >= 335) {
        metadata(15, 13, {std::byte{10}, std::byte{0}, std::byte{0}, std::byte{0}});

        require(current(tracker).observations.at("Metadata: shoulder_left").serializer == "compound_tag", "1.12 shoulder NBT must use serializer 13 and preserve its source index.");
    } else {
        metadata(240, 13, {std::byte{10}, std::byte{0}, std::byte{0}, std::byte{0}});

        require(current(tracker).observations.at("Metadata: score").stale && current(tracker).observations.at("Metadata: score").value == "9", "A serializer unavailable before 1.12 must not apply any metadata prefix.");
    }

    auto unknown = test::pov::spawn(protocol, 43, "zombie");
    Bytes identity{std::byte{43}};
    identity.insert(identity.end(), 16, std::byte{1});

    if (protocol < 315) {
        identity.push_back(std::byte{255});
    } else {
        integer(identity, 255);
    }

    identity.insert(identity.end(), unknown.original.payload.begin() + 18, unknown.original.payload.end());
    unknown.original.payload = std::move(identity);

    observe(tracker, unknown, ++sequence);

    require(
        current(tracker).type_id == 255 &&
        !current(tracker).type_name &&
        current(tracker).position &&
        current(tracker).observations.contains("Velocity"),
        "Unknown mob types must retain identity and spatial evidence across unsigned-byte and VarInt spawn formats."
    );

    const auto lifetime = current(tracker).generation;
    metadata(250, 128, {});

    require(
        current(tracker).generation == lifetime &&
        current(tracker).type_id == 255 &&
        current(tracker).position->x == -47.5,
        "Invalid signed serializer IDs must retain lifetime ownership and valid spatial evidence."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "minecart", {1, 2, 3}, 0, 0, 1), ++sequence);

    require(current(tracker).type_id == 10 && current(tracker).type_name == (protocol < 315 ? "MinecartChest" : "chest_minecart"), "Minecart objectData must select the actual release's subtype independently of mob IDs.");

    Bytes damage;
    fixed(damage, std::bit_cast<std::uint32_t>(1.5f), 4);
    metadata(base + 2, 2, damage);

    require(
        current(tracker).observations.at("Metadata: damage_wobble_strength").value == "1.5" &&
        !current(tracker).observations.contains("Health"),
        "Minecart fields must use Entity inheritance and discard a prior living entity's observations."
    );
    require(
        get_entity_type_name(protocol, 73, true) == (protocol < 315 ? "ThrownPotion" : "potion") &&
        get_entity_type_name(protocol, 75, true) == (protocol < 315 ? "ThrownExpBottle" : "xp_bottle") &&
        get_entity_type_name(protocol, 3, true) == (protocol < 315 ? "AreaEffectCloud" : "area_effect_cloud"),
        "Historical potion, experience bottle and area-cloud objects must not inherit erroneous registry aliases."
    );
}

void check_113_inline_metadata(int protocol) {
    EntityTracker tracker;
    auto spawn = test::pov::spawn(protocol, 43);
    auto& data = spawn.original.payload;
    data.pop_back();
    data.insert(data.end(), {
        std::byte{0},
        std::byte{0},
        std::byte{2},
        std::byte{6},
        std::byte{0},
        std::byte{3},
        std::byte{7},
        std::byte{2}
    });
    fixed(data, std::bit_cast<std::uint32_t>(20.5f), 4);
    data.push_back(std::byte{255});

    observe(tracker, spawn, 1);

    const auto before = current(tracker);

    require(
        before.observations.at("Health").value == "20.5" &&
        before.observations.at("Health").packet_name == "named_entity_spawn" &&
        before.observations.at("Metadata: shared_flags").meaning->value == "sneaking" &&
        !before.observations.at("Metadata #6").meaning &&
        !before.pose,
        "1.13 inline metadata must preserve verified health and shared flags while leaving unverified inherited fields raw."
    );

    auto broken = spawn;
    broken.original.payload.pop_back();

    observe(tracker, broken, 2);

    require(current(tracker).generation == before.generation && current(tracker).observations.at("Health").value == "20.5", "An incomplete inline metadata tail must not replace a valid lifetime or apply a decoded prefix.");

    observe(tracker, test::pov::spawn(protocol, 43, "minecart", {1, 2, 3}, 0, 0, 1), 3);

    require(
        current(tracker).type_id == 10 &&
        current(tracker).type_name == "chest_minecart" &&
        !current(tracker).observations.contains("Health"),
        "1.13 object IDs and minecart data must determine the observed type without borrowing the prior player's metadata."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "minecart", {1, 2, 3}, 0, 0, 99), 4);

    require(
        current(tracker).type_id == 10 &&
        !current(tracker).type_name &&
        current(tracker).position->x == 1,
        "Unverified object variants must preserve spatial identity without fabricating a subtype."
    );

    auto unknown = test::pov::spawn(protocol, 43, "arrow");
    unknown.original.payload[17] = std::byte{127};

    observe(tracker, unknown, 5);

    require(
        current(tracker).type_id == 127 &&
        !current(tracker).type_name &&
        current(tracker).position,
        "Unknown one-byte object IDs must remain observable independently of registry interpretation."
    );
}

void check_packed_legacy(int protocol) {
    EntityTracker tracker;
    std::uint64_t sequence = 0;
    const auto id_bytes = [&] {
        Bytes bytes;

        if (protocol <= 5) {
            fixed(bytes, 43, 4);
        } else {
            integer(bytes, 43);
        }

        return bytes;
    };
    const auto metadata = [&](int index, int serializer, const Bytes& value) {
        auto bytes = id_bytes();
        bytes.push_back(static_cast<std::byte>((serializer << 5) | index));
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.push_back(std::byte{127});

        observe(tracker, packet(protocol, "entity_metadata", bytes), ++sequence);
    };

    observe(tracker, test::pov::spawn(protocol, 43), ++sequence);

    auto player = current(tracker);

    require(
        player.type_name == "player" &&
        !player.type_id &&
        player.uuid == "01010101-0101-0101-0101-010101010101" &&
        (protocol == 47 || (player.name == "Alice" && player.name_source == "named_entity_spawn" && player.observations.contains("Legacy player ID"))),
        "Legacy player identity must preserve inline textual provenance independently of 1.8's binary UUID."
    );

    if (protocol <= 5) {
        Bytes list;
        text(list, "Alice");
        list.push_back(std::byte{0});
        fixed(list, 50, 2);

        observe(tracker, packet(protocol, "player_info", list), ++sequence);

        require(
            current(tracker).state == EntityState::Spawned &&
            tracker.snapshot().stats.profiles == 0 &&
            current(tracker).observations.at("Player list (name match)").value == "offline; ping 50 ms",
            "Name-only player-list removal must neither invent a UUID profile nor despawn its name-matched entity."
        );

        list.pop_back();

        observe(tracker, packet(protocol, "player_info", list), ++sequence);

        require(current(tracker).observations.at("Player list (name match)").stale, "An unreadable name-only profile update must stale the retained list evidence.");

        Bytes identity;
        integer(identity, 43);
        text(identity, "legacy-non-uuid");
        text(identity, "Other");

        if (protocol == 5) {
            integer(identity, 1);
            text(identity, "textures");
            text(identity, "synthetic-texture-property");
            text(identity, "synthetic-signature");
        }

        identity.insert(identity.end(), 16, std::byte{0});
        identity.push_back(std::byte{127});

        observe(tracker, packet(protocol, "named_entity_spawn", identity), ++sequence);

        require(
            !current(tracker).uuid &&
            current(tracker).name == "Other" &&
            current(tracker).observations.at("Legacy player ID").value == "legacy-non-uuid" &&
            (protocol == 4 || (current(tracker).skin && current(tracker).skin->value == "synthetic-texture-property")),
            "A legacy textual identity must remain observable without being promoted to a fabricated UUID; 1.7.6 properties belong to its spawn."
        );
    } else {
        observe(tracker, profile(protocol, "ProfileAlice"), ++sequence);

        require(current(tracker).name == "ProfileAlice" && current(tracker).name_source == "player_info", "1.8's UUID-bearing player list must update the matching player profile.");
    }

    for (const auto* type : {"zombie", "skeleton", "creeper", "cow", "pig", "sheep", "horse", "villager"}) {
        auto spawn = test::pov::spawn(protocol, 43, type, {-0.03125, 64, -4.03125}, 64, -32);
        spawn.original.payload.pop_back();
        spawn.original.payload.push_back(std::byte{102});
        fixed(spawn.original.payload, std::bit_cast<std::uint32_t>(14.5f), 4);
        spawn.original.payload.push_back(std::byte{127});

        observe(tracker, spawn, ++sequence);

        const auto record = current(tracker);

        require(
            record.observations.at("Health").value == "14.5" &&
            record.observations.at("Health").serializer == "float" &&
            record.observations.at("Health").serializer_id == 3 &&
            !record.uuid &&
            record.rotation.head_yaw == 52.03125 &&
            record.position->x == -0.03125,
            "Packed inline metadata and fixed-point spawns must retain inherited health and independent head yaw without a transmitted mob UUID."
        );
    }

    observe(tracker, test::pov::move(protocol, 43, -1, 32, 16), ++sequence);

    require(
        current(tracker).position->x == -0.0625 &&
        current(tracker).position->y == 64 &&
        current(tracker).position->z == -4.03125 &&
        current(tracker).rotation.body_yaw == 45 &&
        current(tracker).rotation.head_yaw == 52.03125,
        "Signed byte deltas must add to exact 1/32 baselines while zero axes and independent head evidence remain exact."
    );

    for (int index = 0; index < 32; ++index) {
        observe(tracker, test::pov::move(protocol, 43, 1), ++sequence);
    }

    require(current(tracker).position->x == 0.9375, "Repeated fixed-point deltas must accumulate without floating-point drift.");

    auto truncated = test::pov::move(protocol, 43, 127);
    truncated.original.payload.pop_back();

    observe(tracker, truncated, ++sequence);

    require(current(tracker).position->x == 0.9375 && !current(tracker).position_issue.empty(), "A truncated movement packet must retain its previous position and invalidate continuity.");

    observe(tracker, test::pov::teleport(protocol, 43, {-1000.03125, 80, 0.03125}, 90, 45), ++sequence);

    require(
        current(tracker).position_issue.empty() &&
        current(tracker).position->x == -1000.03125 &&
        current(tracker).rotation.head_stale,
        "Fixed-point teleports must restore the exact baseline and stale the pre-teleport head evidence."
    );

    auto velocity = id_bytes();

    for (const int component : {-8000, 0, 4000}) {
        fixed(velocity, static_cast<std::uint16_t>(component), 2);
    }

    observe(tracker, packet(protocol, "entity_velocity", velocity), ++sequence);

    require(current(tracker).observations.at("Velocity").value == "-1 / 0 / 0.5", "Legacy velocity shorts retain the independent 1/8000 scale.");

    metadata(0, 0, {std::byte{0x42}});

    require(current(tracker).observations.at("Metadata: shared_flags").meaning->value == "sneaking, unknown bits 0x40", "Legacy shared flags must not borrow glowing or elytra meanings.");

    metadata(12, protocol <= 5 ? 2 : 0, protocol <= 5 ? Bytes{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{254}} : Bytes{std::byte{255}});

    require(!current(tracker).observations.at("Metadata: age").meaning, "Age representation changes must retain numeric evidence without guessed baby or age semantics.");

    observe(tracker, test::pov::spawn(protocol, 43, "pig"), ++sequence);
    metadata(16, 0, {std::byte{1}});

    require(current(tracker).observations.at("Metadata: saddle").meaning->value == "yes", "Legacy saddle state uses a byte at its actual index.");

    observe(tracker, test::pov::spawn(protocol, 43, "horse"), ++sequence);
    metadata(20, 2, {std::byte{0}, std::byte{0}, std::byte{1}, std::byte{2}});

    require(
        current(tracker).observations.at("Metadata: variant").value == "258" &&
        !current(tracker).observations.at("Metadata: variant").meaning,
        "Packed horse variants must preserve the integer without fabricated color enums."
    );

    Bytes unknown_vector;
    fixed(unknown_vector, 0xffffffff, 4);
    fixed(unknown_vector, 64, 4);
    fixed(unknown_vector, 2, 4);
    metadata(30, 6, unknown_vector);

    require(current(tracker).observations.at("Metadata #30").serializer == "block_pos", "Legacy integer triples must retain serializer identity without invented field semantics.");

    Bytes rotations(12, std::byte{0});
    metadata(29, 7, rotations);

    require(current(tracker).observations.contains("Metadata #29") == (protocol == 47), "Rotations exist only in 1.8's packed serializer table.");

    const auto lifetime = current(tracker).generation;
    auto incomplete = id_bytes();
    incomplete.insert(incomplete.end(), {std::byte{0}, std::byte{1}});

    observe(tracker, packet(protocol, "entity_metadata", incomplete), ++sequence);

    require(
        current(tracker).generation == lifetime &&
        current(tracker).observations.at("Metadata: variant").stale &&
        current(tracker).observations.at("Metadata: variant").value == "258",
        "Missing metadata termination must not apply a decoded prefix or corrupt the retained lifetime."
    );

    observe(tracker, test::pov::spawn(protocol, 43, "minecart", {1, 2, 3}, 0, 0, 1), ++sequence);

    require(
        current(tracker).type_id == 10 &&
        current(tracker).type_name == "MinecartChest" &&
        !current(tracker).observations.contains("Health"),
        "Object data selects minecart subtypes without borrowing mob registry IDs or previous health."
    );

    auto equipment = id_bytes();
    fixed(equipment, 4, 2);
    fixed(equipment, 276, 2);
    equipment.push_back(std::byte{1});
    fixed(equipment, 7, 2);

    if (protocol <= 5) {
        const Bytes compressed{
            std::byte{31},
            std::byte{139},
            std::byte{8},
            std::byte{0},
            std::byte{0},
            std::byte{0},
            std::byte{0},
            std::byte{0},
            std::byte{2},
            std::byte{255},
            std::byte{227},
            std::byte{98},
            std::byte{96},
            std::byte{96},
            std::byte{0},
            std::byte{0},
            std::byte{120},
            std::byte{63},
            std::byte{249},
            std::byte{78},
            std::byte{4},
            std::byte{0},
            std::byte{0},
            std::byte{0}
        };
        fixed(equipment, compressed.size(), 2);
        equipment.insert(equipment.end(), compressed.begin(), compressed.end());
    } else {
        equipment.push_back(std::byte{0});
    }

    observe(tracker, packet(protocol, "entity_equipment", equipment), ++sequence);

    require(current(tracker).observations.at("Equipment: helmet").meaning->value == "Diamond Sword x1 | damage/data 7", "Legacy equipment slot four is helmet, with short item IDs, damage and correctly bounded optional NBT.");

    auto attributes = id_bytes();
    fixed(attributes, 1, 4);
    text(attributes, "generic.maxHealth");
    fixed(attributes, std::bit_cast<std::uint64_t>(40.0), 8);

    if (protocol <= 5) {
        fixed(attributes, 1, 2);
    } else {
        integer(attributes, 1);
    }

    attributes.insert(attributes.end(), 16, std::byte{1});
    fixed(attributes, std::bit_cast<std::uint64_t>(2.5), 8);
    attributes.push_back(std::byte{1});

    observe(tracker, packet(protocol, "update_attributes", attributes), ++sequence);

    require(current(tracker).observations.at("Attribute: \"generic.maxHealth\"").value.find("2.5") != std::string::npos, "Legacy update_attributes must retain string identifiers and UUID modifiers with the correct modifier-count representation.");

    auto effect = id_bytes();
    effect.insert(effect.end(), {std::byte{1}, std::byte{2}});

    if (protocol <= 5) {
        fixed(effect, 1200, 2);
    } else {
        integer(effect, 1200);
        effect.push_back(std::byte{0});
    }

    observe(tracker, packet(protocol, "entity_effect", effect), ++sequence);

    require(current(tracker).observations.at("Effect: Speed (#1)").value.find("1200") != std::string::npos, "Legacy effect IDs and short versus VarInt durations must retain their exact evidence.");

    auto remove_effect = id_bytes();
    remove_effect.push_back(std::byte{1});

    observe(tracker, packet(protocol, "remove_entity_effect", remove_effect), ++sequence);

    require(current(tracker).observations.at("Effect: Speed (#1)").value == "removed (observed)", "Effect removal must update only its observed effect slot.");

    Bytes status;
    fixed(status, 43, 4);
    status.push_back(std::byte{2});

    observe(tracker, packet(protocol, "entity_status", status), ++sequence);

    require(current(tracker).observations.at("Entity status").value == "2", "Legacy status bytes must remain raw rather than borrow modern status enums.");

    auto attachment = Bytes{};
    fixed(attachment, 43, 4);
    fixed(attachment, 99, 4);
    attachment.push_back(std::byte{0});

    observe(tracker, packet(protocol, "attach_entity", attachment), ++sequence);
    attachment.back() = std::byte{1};

    observe(tracker, packet(protocol, "attach_entity", attachment), ++sequence);

    require(current(tracker).observations.at("Vehicle").value == "99" && current(tracker).observations.at("Leash holder").value == "99", "Legacy attachments must distinguish vehicle and leash evidence.");

    observe(tracker, test::pov::remove(protocol, 43), ++sequence);
    observe(tracker, test::pov::spawn(protocol, 43, "zombie"), ++sequence);

    require(
        current(tracker).generation != lifetime &&
        current(tracker).observations.size() == 1 &&
        !current(tracker).observations.contains("Vehicle"),
        "Removal and numeric ID reuse must isolate all metadata, equipment, attribute and relationship evidence."
    );

    auto unknown = test::pov::spawn(protocol, 43, "minecart", {1, 2, 3}, 0, 0, -1);
    unknown.original.payload[1] = std::byte{99};

    observe(tracker, unknown, ++sequence);

    require(
        current(tracker).type_id == 99 &&
        !current(tracker).type_name &&
        current(tracker).position &&
        !current(tracker).observations.contains("Velocity"),
        "Unknown objects with negative object data must remain observable without nonexistent conditional velocity bytes."
    );

    unknown.original.payload[1] = std::byte{255};

    observe(tracker, unknown, ++sequence);

    require(
        current(tracker).type_id == -1 &&
        !current(tracker).type_name &&
        current(tracker).position,
        "Unknown signed object-type bytes must remain raw identities without being mistaken for invalid entity IDs."
    );

    Bytes orb;
    integer(orb, 43);
    fixed(orb, 0xffffffff, 4);
    fixed(orb, 2048, 4);
    fixed(orb, 32, 4);
    fixed(orb, 5, 2);

    observe(tracker, packet(protocol, "spawn_entity_experience_orb", orb), ++sequence);

    require(
        current(tracker).type_name == "experience_orb" &&
        current(tracker).position->x == -0.03125 &&
        !current(tracker).uuid,
        "Experience orbs must use their dedicated fixed-point spawn without fabricated UUIDs."
    );

    Bytes painting;
    integer(painting, 43);
    text(painting, "Kebab");

    if (protocol <= 5) {
        fixed(painting, 0xffffffff, 4);
        fixed(painting, 64, 4);
        fixed(painting, 2, 4);
        fixed(painting, 0, 4);
    } else {
        fixed(painting, (std::uint64_t{0x3ffffff} << 38) | (std::uint64_t{64} << 26) | 2, 8);
        painting.push_back(std::byte{0});
    }

    observe(tracker, packet(protocol, "spawn_entity_painting", painting), ++sequence);

    require(
        current(tracker).type_name == "painting" &&
        current(tracker).position->x == -1 &&
        current(tracker).position->y == 64,
        "Painting block coordinates must remain distinct from entity fixed-point coordinates."
    );
    require(
        get_entity_type_name(protocol, 62, true) == "ThrownEgg" &&
        !get_entity_type_name(protocol, 11, true) &&
        !get_entity_type_name(protocol, 74, true) &&
        (protocol != 47 || !get_entity_type_name(protocol, 7)),
        "Object dispatch corrections and ambiguous protocol-47 registry IDs must preserve verified boundaries."
    );
}

void check_768_sync() {
    EntityTracker tracker;

    observe(tracker, test::pov::spawn(768, 43, "zombie"), 1);
    Bytes sync{std::byte{43}};

    for (const double value : {123.125, 70.0, -456.25, 8000.0, -3000.0, 999.0}) {
        fixed(sync, std::bit_cast<std::uint64_t>(value), 8);
    }

    fixed(sync, std::bit_cast<std::uint32_t>(60.0f), 4);
    fixed(sync, std::bit_cast<std::uint32_t>(-10.0f), 4);
    sync.push_back(std::byte{1});

    observe(tracker, packet(768, "sync_entity_position", sync), 2);

    require(
        current(tracker).position->x == 123.125 &&
        current(tracker).position->z == -456.25 &&
        current(tracker).rotation.body_yaw == 60,
        "768 synchronization is an absolute position/rotation observation; velocity fields are not position deltas."
    );

    observe(tracker, test::pov::teleport(768, 43, {1, 80, 2}, 15, 5, 9), 3);

    require(
        current(tracker).position->x == 124.125 &&
        current(tracker).position->y == 80 &&
        current(tracker).position->z == 2 &&
        current(tracker).rotation.body_yaw == 75 &&
        current(tracker).rotation.pitch == 5,
        "768 teleports apply relative position and angle flags independently, unlike absolute synchronization."
    );
}

void check_reconfiguration(int protocol) {
    EntityTracker tracker;
    const auto source = test::world::fixture(protocol);

    observe(tracker, packet(protocol, "login", test::world::payload(source, "login")), 1);

    const auto before = tracker.snapshot().local_player;

    require(before.has_value() && tracker.snapshot().dimension == "minecraft:overworld", "Historical login must retain local identity and world name.");

    observe(tracker, test::pov::spawn(protocol, 43, "zombie"), 2);
    observe(tracker, packet(protocol, "start_configuration", {}), 3);

    require(
        !tracker.snapshot().local_player &&
        tracker.snapshot().entries.empty() &&
        tracker.history(before->id, before->generation).lifetimes.front().state == EntityState::EvidenceGap,
        "Configuration restart must close all old world and entity ownership before new Play evidence."
    );

    auto login = packet(protocol, "login", test::world::payload(source, "login"));
    login.protocol_generation = 7;

    observe(tracker, login, 4);

    const auto after = tracker.snapshot().local_player;

    require(
        after &&
        after->generation != before->generation &&
        !after->position &&
        !after->pose &&
        after->observations.empty(),
        "Returning from configuration must establish a new local lifetime without old position, pose or metadata."
    );
}

void check_pose_families() {
    for (const int protocol : {757, 758, 759, 760, 761}) {
        EntityTracker tracker;

        observe(tracker, test::pov::spawn(protocol, 43), 1);
        observe(tracker, test::target::pose(protocol, 43, 10), 2);

        const auto pose = current(tracker).observations.at("Metadata: pose");
        const auto expected = protocol <= 758 ? "Unknown pose 10" : protocol <= 760 ? "Roaring" : "Sitting";

        require(pose.meaning && pose.meaning->value == expected, "Historical pose IDs must not borrow a later release's Sitting entry.");
    }

    EntityTracker fox;

    observe(fox, test::pov::spawn(757, 43, "fox"), 1);
    observe(fox, health({757, 111, 107, 719, 2, -1}), 2);

    require(!current(fox).observations.contains("Health") && current(fox).observations.contains("Metadata #9"), "Verified shared fields must not promote unverified entity-specific inheritance into health semantics.");
}

}

int main() {
    try {
        for (const auto release : {
            Release{107, -1, 54, 276, 2, -1},
            Release{108, -1, 54, 276, 2, -1},
            Release{110, -1, 54, 276, 2, -1},
            Release{210, -1, 54, 276, 2, -1},
            Release{315, -1, 54, 276, 2, -1},
            Release{316, -1, 54, 276, 2, -1},
            Release{340, -1, 54, 276, 2, -1},
            Release{393, 92, 87, 488, 2, -1},
            Release{404, 92, 87, 493, 2, -1},
            Release{477, 100, 94, 541, 2, -1},
            Release{480, 100, 94, 541, 2, -1},
            Release{485, 100, 94, 541, 2, -1},
            Release{498, 100, 94, 541, 2, -1},
            Release{578, 101, 95, 541, 2, -1},
            Release{735, 105, 101, 595, 2, -1},
            Release{751, 106, 102, 603, 2, -1},
            Release{755, 111, 107, 719, 2, -1},
            Release{756, 111, 107, 719, 2, -1},
            Release{757, 111, 107, 719, 2, -1},
            Release{760, 116, 112, 755, 2, -1},
            Release{761, 117, 113, 772, 3, -1},
            Release{764, 122, 118, 797, 3, -1},
            Release{766, 128, 124, 837, 3, 19},
            Release{768, 148, 144, 860, 3, 24}
        }) {
            check_identity_and_metadata(release);
            check_properties(release);
        }

        for (const int protocol : {477, 480, 498, 578, 735, 751, 755, 756}) {
            check_common_mob_metadata(protocol);
            check_historical_respawn(protocol);
        }

        for (const int protocol : {477, 480, 485, 490, 498, 578}) {
            check_flattened_metadata(protocol);
        }

        for (const int protocol : {107, 110, 210, 315, 316, 340}) {
            check_legacy_metadata(protocol);
            check_historical_respawn(protocol);
        }

        check_113_inline_metadata(393);
        check_113_inline_metadata(404);
        check_historical_respawn(393);
        check_historical_respawn(404);

        for (int protocol : {4, 5, 47}) {
            check_packed_legacy(protocol);
            check_historical_respawn(protocol);
        }

        check_768_sync();
        check_reconfiguration(764);
        check_reconfiguration(768);
        check_pose_families();
        std::puts("PASS: synthetic historical entity formats, profiles, metadata, movement, attributes and 768 synchronization");

        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
