// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "research/EntityTracker.hpp"
#include "research/EntityGeometry.hpp"
#include "protocol/LocalGeometry.hpp"

#include <cmath>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <iostream>

namespace {

using m1tmc::EntityTracker;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::test::require;
using nlohmann::json;
using std::byte;
using std::int32_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

void varint(vector<byte>& bytes, int32_t value) {
    auto remaining = std::bit_cast<std::uint32_t>(value);
    do {
        const auto part = remaining & 127;
        remaining >>= 7;
        bytes.push_back(static_cast<byte>(part | (remaining ? 128 : 0)));
    } while (remaining);
}

void text(vector<byte>& bytes, string_view value) {
    varint(bytes, static_cast<int32_t>(value.size()));
    for (const unsigned char character : value) {
        bytes.push_back(static_cast<byte>(character));
    }
}

std::optional<int32_t> serializer_id(const json& value, string_view name) {
    if (value.is_object()) {
        if (value.contains("mappings")) {
            const auto& mappings = value.at("mappings");
            const bool metadata = std::ranges::any_of(mappings, [](const auto& entry) { return entry == "pose"; });
            if (metadata) {
                for (const auto& [key, label] : mappings.items()) {
                    if (label.is_string() && string_view(label.get_ref<const string&>()) == name) {
                        return std::stoi(key);
                    }
                }
            }
        }
        for (const auto& entry : value) {
            if (const auto result = serializer_id(entry, name)) {
                return result;
            }
        }
    } else if (value.is_array()) {
        for (const auto& entry : value) {
            if (const auto result = serializer_id(entry, name)) {
                return result;
            }
        }
    }
    return {};
}

int32_t metadata_index(int32_t protocol, string_view type, string_view name) {
    for (int32_t index = 0; index < 255; ++index) {
        if (m1tmc::get_entity_metadata_name(protocol, type, index) == name) {
            return index;
        }
    }
    throw std::runtime_error("Fixture metadata field unavailable: " + string(type) + '/' + string(name));
}

PlayPacketEvent packet(uint64_t sequence, int32_t protocol, string_view name, vector<byte> bytes) {
    PlayPacketEvent event;
    event.session_id = "metadata-session";
    event.protocol_generation = 2;
    event.origin = m1tmc::PlayPacketOrigin::Received;
    event.sequence = sequence;
    event.original.context = {protocol, ProtocolState::Play, PacketDirection::ServerToClient};
    const auto names = m1tmc::get_play_packet_names(event.original.context);
    const auto found = std::ranges::find(names, name);
    require(found != names.end(), "Fixture packet must belong to the actual protocol.");
    event.original.identifier = static_cast<int32_t>(found - names.begin());
    event.original.payload = std::move(bytes);
    return event;
}

PlayPacketEvent spawn(uint64_t sequence, int32_t protocol, string_view type) {
    int32_t type_id = 0;
    while (type_id < 256 && m1tmc::get_entity_type_name(protocol, type_id) != type) {
        ++type_id;
    }
    require(type_id < 256, "Fixture entity type must belong to the actual protocol registry.");
    vector<byte> bytes{byte{42}};
    bytes.insert(bytes.end(), 16, byte{0});
    varint(bytes, type_id);
    bytes.insert(bytes.end(), protocol >= 773 ? 29 : 34, byte{0});
    return packet(sequence, protocol, "spawn_entity", bytes);
}

PlayPacketEvent metadata(uint64_t sequence, int32_t protocol, string_view type, string_view name, string_view serializer, vector<byte> bytes) {
    const auto id = serializer_id(m1tmc::get_play_packet_schema(protocol)->at("types"), serializer);
    require(id.has_value(), "Fixture serializer must belong to the actual protocol schema.");
    vector<byte> payload{byte{42}, static_cast<byte>(metadata_index(protocol, type, name))};
    varint(payload, *id);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
    payload.push_back(byte{255});
    return packet(sequence, protocol, "entity_metadata", payload);
}

m1tmc::EntityObservation observation(const EntityTracker& tracker, string_view name) {
    const auto snapshot = tracker.snapshot();
    require(snapshot.entries.size() == 1, "Fixture must retain one open entity lifetime.");
    const auto found = snapshot.entries.front().observations.find("Metadata: " + string(name));
    require(found != snapshot.entries.front().observations.end(), "Fixture must retain metadata: " + string(name));
    return found->second;
}

string meaning(const EntityTracker& tracker, string_view name) {
    const auto value = observation(tracker, name);
    require(value.meaning.has_value(), "Metadata must have a semantic summary: " + string(name));
    return value.meaning->value;
}

PlayPacketEvent registry(uint64_t sequence, string_view name, const vector<string>& entries, int32_t protocol = 772) {
    auto event = packet(sequence, protocol, "entity_metadata", {});
    event.original.context.state = ProtocolState::Configuration;
    event.protocol_generation = 1;
    event.original.identifier = 7;
    text(event.original.payload, name);
    varint(event.original.payload, static_cast<int32_t>(entries.size()));
    for (const auto& entry : entries) {
        text(event.original.payload, entry);
        event.original.payload.push_back(byte{0});
    }
    return event;
}

void finish_configuration(EntityTracker& tracker, uint64_t sequence, int32_t protocol = 772) {
    auto event = registry(sequence, "unused", {}, protocol);
    event.original.identifier = 3;
    event.original.context.direction = PacketDirection::ClientToServer;
    event.original.payload.clear();
    tracker.record(event);
}

void test_family_flags_and_packed_appearance() {
    EntityTracker sheep;
    sheep.record(spawn(1, 772, "sheep"));
    sheep.record(metadata(2, 772, "sheep", "wool", "byte", {byte{63}}));
    require(meaning(sheep, "wool") == "Color: Black; sheared; unknown bits 0x20", "Wool must separate color, shearing and unknown bits.");
    const auto raw = observation(sheep, "wool");
    require(raw.value == "63" && raw.metadata_index == 17 && raw.serializer_id == 0 && raw.serializer == "byte" && raw.field_type.find("i8") != string::npos,
        "Interpretation must retain the actual raw value, inherited index, serializer and decoded field type.");
    sheep.record(metadata(3, 772, "sheep", "wool", "byte", {byte{0}}));
    require(meaning(sheep, "wool") == "Color: White", "Observed zero wool must mean white rather than missing data.");

    for (const string_view type : {"cat", "wolf", "parrot"}) {
        EntityTracker tameable;
        tameable.record(spawn(1, 772, type));
        tameable.record(metadata(2, 772, type, "flags", "byte", {byte{7}}));
        const auto state = meaning(tameable, "flags");
        require(state.find("sitting") != string::npos && state.find("tamed") != string::npos && state.find("unknown bits 0x2") != string::npos,
            "Related tameable animals must share known bits without inventing meanings for reserved bits.");
    }
    EntityTracker fox;
    fox.record(spawn(1, 772, "fox"));
    fox.record(metadata(2, 772, "fox", "flags", "byte", {byte{21}}));
    require(meaning(fox, "flags") == "sitting; crouching; pouncing", "Fox flags must use their own behavior meanings rather than tameable flags.");
    fox.record(metadata(3, 772, "fox", "mob_flags", "byte", {byte{5}}));
    require(meaning(fox, "mob_flags").find("AI disabled") != string::npos && meaning(fox, "mob_flags").find("aggressive") != string::npos,
        "Inherited mob flags must be shared independently of entity-specific flags.");

    EntityTracker horse;
    horse.record(spawn(1, 772, "horse"));
    vector<byte> packed;
    varint(packed, 0x1000103);
    horse.record(metadata(2, 772, "horse", "type_variant", "int", packed));
    require(meaning(horse, "type_variant") == "Coat: Brown; Markings: White stockings; unknown bits 0x1000000",
        "Packed horse appearance must retain unknown high bits and independently interpret coat and markings.");
}

void test_villagers_and_enum_boundaries() {
    for (const string_view type : {"villager", "zombie_villager"}) {
        EntityTracker tracker;
        tracker.record(spawn(1, 762, type));
        tracker.record(metadata(2, 762, type, "villager_data", "villager_data", {byte{0}, byte{5}, byte{3}}));
        require(meaning(tracker, "villager_data") == "Desert | Farmer | Journeyman (level 3)",
            "Living and zombie villagers must share profession, biome type and trade-level interpretation.");
    }
    EntityTracker axolotl;
    axolotl.record(spawn(1, 772, "axolotl"));
    axolotl.record(metadata(2, 772, "axolotl", "variant", "int", {byte{4}}));
    require(meaning(axolotl, "variant") == "Blue", "Known enum values must use the entity's own variant mapping.");
    axolotl.record(metadata(3, 772, "axolotl", "variant", "int", {byte{99}}));
    require(meaning(axolotl, "variant") == "Unknown value 99", "Unknown enum values must remain identifiable rather than being clamped to a known variant.");
    axolotl.record(metadata(4, 772, "axolotl", "variant", "byte", {byte{4}}));
    require(!observation(axolotl, "variant").meaning, "A matching field index with the wrong serializer must remain raw.");

    EntityTracker old_cat;
    old_cat.record(spawn(1, 762, "cat"));
    old_cat.record(metadata(2, 762, "cat", "variant", "cat_variant", {byte{2}}));
    require(meaning(old_cat, "variant") == "Red", "Older static cat variant registries must retain their versioned meanings.");
    require(!m1tmc::get_entity_metadata_semantics(340, "sheep", "wool", "byte") &&
            !m1tmc::get_entity_metadata_semantics(775, "sheep", "wool", "byte") &&
            !m1tmc::get_entity_metadata_semantics(772, "unknown_entity", "mob_flags", "byte"),
        "Unverified protocols and unknown class layouts must not borrow another entity's semantics.");
    require(metadata_index(772, "sheep", "wool") == 17 && metadata_index(775, "sheep", "wool") == 18,
        "Fixtures must exercise the inherited metadata shift introduced by age locking.");

    EntityTracker shifted;
    shifted.record(spawn(1, 775, "sheep"));
    shifted.record(metadata(2, 775, "sheep", "wool", "byte", {byte{14}}));
    require(observation(shifted, "wool").metadata_index == 18 && !observation(shifted, "wool").meaning,
        "A newer inherited field index must retain raw evidence without borrowing unverified packed-bit semantics.");

    EntityTracker panda;
    panda.record(spawn(1, 774, "panda"));
    panda.record(metadata(2, 774, "panda", "main_gene", "byte", {byte{4}}));
    panda.record(metadata(3, 774, "panda", "hidden_gene", "byte", {byte{0}}));
    require(meaning(panda, "main_gene") == "Brown" && meaning(panda, "hidden_gene") == "Normal",
        "Entity-specific genes must preserve an observed zero separately from missing traits in a later supported protocol.");
}

void test_block_and_target_references() {
    EntityTracker enderman;
    enderman.record(spawn(1, 772, "enderman"));
    require(!m1tmc::available_block_states(), "Cold entity metadata must not initialize the entire material catalog on the packet thread.");
    enderman.record(metadata(2, 772, "enderman", "carry_state", "optional_block_state", {byte{2}}));
    require(meaning(enderman, "carry_state") == "Unknown block state #1" && !m1tmc::available_block_states(),
        "While names load, carried blocks must preserve raw numeric identity without blocking observation.");
    require(m1tmc::builtin_block_states() != nullptr, "The application resource worker must be able to prepare verified block identities.");
    enderman.record(metadata(2, 772, "enderman", "carry_state", "optional_block_state", {byte{0}}));
    require(meaning(enderman, "carry_state") == "Not set (observed)", "An explicitly empty carried block must remain distinct from missing metadata.");
    enderman.record(metadata(3, 772, "enderman", "carry_state", "optional_block_state", {byte{2}}));
    require(meaning(enderman, "carry_state") == "Stone" && observation(enderman, "carry_state").value == "2",
        "Carried blocks must reuse the versioned block-state registry after decoding the optional reference bias.");
    vector<byte> unknown;
    varint(unknown, 100000);
    enderman.record(metadata(4, 772, "enderman", "carry_state", "optional_block_state", unknown));
    require(meaning(enderman, "carry_state") == "Unknown block state #99999", "Out-of-range block states must retain their exact IDs.");

    EntityTracker display;
    display.record(spawn(1, 772, "block_display"));
    display.record(metadata(2, 772, "block_display", "block_state", "block_state", {byte{0}}));
    require(meaning(display, "block_state") == "Air", "Direct block-state zero must remain air rather than an absent optional reference.");

    EntityTracker guardian;
    guardian.record(spawn(1, 772, "guardian"));
    guardian.record(metadata(2, 772, "guardian", "attack_target", "int", {byte{42}}));
    require(meaning(guardian, "attack_target") == "Entity #42", "Guardian targets must use direct IDs rather than the frog's biased optional encoding.");
    guardian.record(metadata(3, 772, "guardian", "attack_target", "int", {byte{0}}));
    require(meaning(guardian, "attack_target") == "Not set (observed)", "The direct target sentinel must remain explicitly absent.");
}

void test_registry_identity_and_lifecycle() {
    EntityTracker tracker;
    tracker.record(registry(1, "minecraft:wolf_variant", {"example:ashen", "minecraft:pale"}));
    finish_configuration(tracker, 2);
    tracker.record(spawn(3, 772, "wolf"));
    tracker.record(metadata(4, 772, "wolf", "variant", "wolf_variant", {byte{0}}));
    require(meaning(tracker, "variant") == "example:ashen", "A custom registry identity must be preserved across the Configuration-to-Play generation transition.");
    tracker.record(metadata(5, 772, "wolf", "variant", "wolf_variant", {byte{1}}));
    require(meaning(tracker, "variant") == "Pale", "Vanilla names must resolve through the observed registry order.");
    tracker.record(metadata(6, 772, "wolf", "variant", "wolf_variant", {byte{99}}));
    require(meaning(tracker, "variant").find("#99 (identity unavailable)") != string::npos,
        "Unknown registry references must preserve their zero-based ID rather than inventing a vanilla identity.");
    auto replacement = spawn(7, 772, "wolf");
    replacement.session_id = "replacement-session";
    tracker.record(replacement);
    auto changed = metadata(8, 772, "wolf", "variant", "wolf_variant", {byte{0}});
    changed.session_id = replacement.session_id;
    tracker.record(changed);
    require(meaning(tracker, "variant").find("#0 (identity unavailable)") != string::npos,
        "Session replacement must not carry registry identities into a new connection.");

    EntityTracker older;
    older.record(registry(1, "minecraft:wolf_variant", {"example:ashen"}, 769));
    finish_configuration(older, 2, 769);
    older.record(spawn(3, 769, "wolf"));
    older.record(metadata(4, 769, "wolf", "variant", "wolf_variant", {byte{1}}));
    require(meaning(older, "variant") == "example:ashen", "Older registry holders must decode their reference bias rather than using the later direct-ID format.");

    EntityTracker incomplete;
    incomplete.record(registry(1, "minecraft:wolf_variant", {"example:old"}));
    auto lost = registry(2, "minecraft:cat_variant", {"example:new"});
    lost.dropped_events_before = 1;
    incomplete.record(lost);
    finish_configuration(incomplete, 3);
    incomplete.record(spawn(4, 772, "wolf"));
    incomplete.record(metadata(5, 772, "wolf", "variant", "wolf_variant", {byte{0}}));
    require(meaning(incomplete, "variant").find("identity unavailable") != string::npos,
        "Missing configuration observations must invalidate incomplete registry identities.");

    auto reconfigure = registry(9, "minecraft:wolf_variant", {"example:renewed"});
    reconfigure.protocol_generation = 3;
    tracker.record(reconfigure);
    auto finished = registry(10, "unused", {});
    finished.protocol_generation = 3;
    finished.original.identifier = 3;
    finished.original.payload.clear();
    tracker.record(finished);
    auto renewed = spawn(11, 772, "wolf");
    renewed.protocol_generation = 4;
    tracker.record(renewed);
    auto updated = metadata(12, 772, "wolf", "variant", "wolf_variant", {byte{0}});
    updated.protocol_generation = 4;
    tracker.record(updated);
    require(meaning(tracker, "variant") == "example:renewed", "Reconfiguration must close old lifetimes and retain only the newly observed registry names.");

    EntityTracker cat;
    cat.record(registry(1, "minecraft:cat_variant", {"example:striped"}));
    finish_configuration(cat, 2);
    cat.record(spawn(3, 772, "cat"));
    cat.record(metadata(4, 772, "cat", "variant", "cat_variant", {byte{0}}));
    require(meaning(cat, "variant") == "example:striped", "Data-driven cat variants must not borrow their older built-in ordering.");

    EntityTracker villager;
    villager.record(spawn(1, 772, "villager"));
    villager.record(metadata(2, 772, "villager", "villager_data", "villager_data", {byte{0}, byte{0}, byte{0}}));
    require(meaning(villager, "villager_data") == "Desert | None | Unknown (level 0)",
        "Villager types and professions remain built-in registries, including explicit zero values in newer protocols.");
    villager.record(metadata(3, 772, "villager", "villager_data", "villager_data", {byte{99}, byte{99}, byte{6}}));
    require(meaning(villager, "villager_data") == "Unknown value 99 | Unknown value 99 | Unknown value 6 (level 6)",
        "Unrecognized structured identifiers must retain their exact numbers.");
    villager.record(packet(4, 772, "entity_destroy", {byte{1}, byte{42}}));
    villager.record(spawn(5, 772, "villager"));
    require(villager.snapshot().entries.front().observations.size() == 1 && villager.snapshot().entries.front().observations.contains("Velocity"),
        "ID reuse must create an independent lifetime with only its newly observed spawn velocity.");
}

void test_optional_and_configuration_errors() {
    EntityTracker fox;
    fox.record(spawn(1, 772, "fox"));
    fox.record(metadata(2, 772, "fox", "trusted_0", "optional_uuid", {byte{0}}));
    require(meaning(fox, "trusted_0") == "Not set (observed)", "An absent optional value must not produce a blank label.");
    vector<byte> uuid{byte{1}};
    uuid.insert(uuid.end(), 16, byte{0});
    uuid.back() = byte{7};
    fox.record(metadata(3, 772, "fox", "trusted_0", "optional_uuid", uuid));
    require(meaning(fox, "trusted_0").ends_with("000000000007"), "Observed trust relationships must retain exact UUID identity.");
    auto truncated = metadata(4, 772, "fox", "trusted_0", "optional_uuid", uuid);
    truncated.original.payload.pop_back();
    fox.record(truncated);
    require(observation(fox, "trusted_0").stale, "Unreadable updates must retain prior relationship evidence as stale.");

    EntityTracker frog;
    frog.record(spawn(1, 772, "frog"));
    frog.record(metadata(2, 772, "frog", "tongue_target", "optional_unsigned_int", {byte{1}}));
    require(meaning(frog, "tongue_target") == "Entity #0", "A valid numeric entity ID zero must remain distinct from an absent reference.");
    frog.record(metadata(3, 772, "frog", "tongue_target", "optional_unsigned_int", {byte{0}}));
    require(meaning(frog, "tongue_target") == "Not set (observed)", "The optional reference sentinel must be interpreted before subtracting its bias.");

    auto valid = registry(1, "minecraft:wolf_variant", {"example:ashen"});
    require(m1tmc::decode_configuration_registry_names(valid.original.payload).has_value(), "Registry names must decode even when known-pack entry bodies are omitted.");
    auto with_data = valid.original.payload;
    with_data.at(with_data.size() - 1) = byte{1};
    with_data.push_back(byte{10});
    with_data.push_back(byte{0});
    const auto decoded = m1tmc::decode_configuration_registry_names(with_data);
    require(decoded && decoded->entries == vector<string>{"example:ashen"}, "Registry names must also decode entries with anonymous compound NBT bodies.");
    with_data.push_back(byte{0});
    require(!m1tmc::decode_configuration_registry_names(with_data), "Trailing data must not be accepted as a complete registry observation.");
    valid.original.payload.pop_back();
    require(!m1tmc::decode_configuration_registry_names(valid.original.payload), "Truncated registry entries must not publish partial identities.");
    auto excessive = registry(1, "minecraft:wolf_variant", {});
    excessive.original.payload.clear();
    text(excessive.original.payload, "minecraft:wolf_variant");
    varint(excessive.original.payload, 1025);
    require(!m1tmc::decode_configuration_registry_names(excessive.original.payload), "Registry retention must obey the decoder's entry budget.");
}

void test_registry_retention_and_generation_boundaries() {
    EntityTracker unrelated;
    unrelated.record(registry(1, "minecraft:wolf_variant", {"example:ashen"}));
    vector<string> biomes;
    for (int32_t index = 0; index < 1025; ++index) {
        biomes.push_back("example:biome_" + std::to_string(index));
    }
    unrelated.record(registry(2, "minecraft:worldgen/biome", biomes));
    finish_configuration(unrelated, 3);
    unrelated.record(spawn(4, 772, "wolf"));
    unrelated.record(metadata(5, 772, "wolf", "variant", "wolf_variant", {byte{0}}));
    require(meaning(unrelated, "variant") == "example:ashen",
        "An unrelated registry exceeding entity-inspection budgets must not discard valid entity variant names.");

    vector<string> names;
    for (int32_t index = 0; index < 200; ++index) {
        names.push_back("example:" + string(220, 'a') + std::to_string(index));
    }
    EntityTracker bounded;
    uint64_t sequence = 0;
    for (const string_view name : {"wolf_variant", "cat_variant", "frog_variant", "cow_variant", "pig_variant", "chicken_variant"}) {
        const auto event = registry(++sequence, "minecraft:" + string(name), names);
        require(m1tmc::decode_configuration_registry_names(event.original.payload).has_value(), "Each registry fixture must fit the per-packet decoding budget.");
        bounded.record(event);
    }
    finish_configuration(bounded, ++sequence);
    bounded.record(spawn(++sequence, 772, "chicken"));
    bounded.record(metadata(++sequence, 772, "chicken", "variant", "chicken_variant", {byte{0}}));
    require(meaning(bounded, "variant").find("identity unavailable") != string::npos,
        "Collectively oversized registry observations must stay bounded without publishing an incorrect identity.");

    EntityTracker generation;
    generation.record(registry(1, "minecraft:wolf_variant", {"example:earlier"}));
    finish_configuration(generation, 2);
    auto next = spawn(3, 772, "wolf");
    next.protocol_generation = 3;
    generation.record(next);
    auto update = metadata(4, 772, "wolf", "variant", "wolf_variant", {byte{0}});
    update.protocol_generation = 3;
    generation.record(update);
    require(meaning(generation, "variant").find("identity unavailable") != string::npos,
        "A skipped generation boundary must not promote registry names into an unrelated Play context.");
}

void test_bundled_entity_references() {
    std::size_t releases = 0;
    for (const auto& definition : m1tmc::supported_protocols()) {
        const auto names = m1tmc::get_entity_type_names(definition.version);
        const auto item = std::ranges::find_if(names, [](auto name) { return name == "item" || name == "Item"; });
        require(item != names.end(), "Every supported registry must identify dropped items.");
        for (const auto release : definition.minecraft_releases) {
            ++releases;
            const auto* version = m1tmc::builtin_entity_geometry_version(definition.version, release);
            require(version && version->matches(definition.version, release), "Every exact release must have its own verified entity reference source.");
            const auto dimensions = m1tmc::get_entity_type_dimensions(definition.version, *item, release);
            require(dimensions && (*dimensions)[0] > 0 && (*dimensions)[0] <= 1 && (*dimensions)[1] > 0 && (*dimensions)[1] <= 1,
                "Historical and modern registry names must resolve trustworthy reference dimensions without detailed block models.");
            require(!m1tmc::available_local_geometry(definition.version, release), "Reference tests must not depend on optional geometry preparation.");
            require(!m1tmc::get_entity_type_dimensions(definition.version, "invented_entity", release), "Unknown identities must never receive invented dimensions.");
        }
        require(m1tmc::get_entity_type_dimensions(definition.version, *item).has_value(),
            "A dimension common to all exact releases may be used before exact-release detection completes.");
    }
    require(releases == 84 && m1tmc::supported_protocols().size() == 52, "The complete maintained exact-release catalog must be checked.");
    require(!m1tmc::get_entity_type_dimensions(47, "Creeper", "1.21.8") && !m1tmc::get_entity_type_dimensions(772, "creeper", "unknown"),
        "Reference dimensions must never cross protocol or unknown-release ownership.");
    m1tmc::EntityRecord rabbit;
    rabbit.protocol = 47;
    rabbit.type_name = "Rabbit";
    const auto adult = m1tmc::observed_entity_geometry(rabbit, "1.8.9");
    rabbit.observations["Metadata: baby"].value = "true";
    const auto baby = m1tmc::observed_entity_geometry(rabbit, "1.8.9");
    require(adult && baby && baby->adjusted && std::abs(baby->width - adult->width * 0.4) < 1e-6,
        "Observed historical age adjustments must remain distinct from the verified reference default.");
    m1tmc::EntityRecord slime;
    slime.protocol = 772;
    slime.type_name = "slime";
    const auto base = m1tmc::observed_entity_geometry(slime, "1.21.8");
    slime.observations["Metadata: size"].value = "4";
    slime.observations["Scale"].value = "2";
    const auto large = m1tmc::observed_entity_geometry(slime, "1.21.8");
    require(base && large && large->adjusted && large->scale == 2 && std::abs(large->width - base->width * 8) < 1e-6,
        "Observed size and supported scale must adjust the same reference used by the inspector and viewport.");
}

void test_modern_metadata_layouts() {
    for (const int protocol : {773, 774, 775, 776, 777}) {
        EntityTracker tracker;
        tracker.record(spawn(1, protocol, "zombie"));
        tracker.record(metadata(2, protocol, "zombie", "shared_flags", "byte", {byte{96}}));
        require(meaning(tracker, "shared_flags").find("invisible") != string::npos &&
                meaning(tracker, "shared_flags").find("glowing") != string::npos,
            "Verified modern shared flags must retain their meanings after serializer and registry changes.");
        tracker.record(metadata(3, protocol, "zombie", "pose", "pose", {byte{5}}));
        require(meaning(tracker, "pose") == "Crouching" && tracker.snapshot().entries.front().pose->value == 5 &&
                observation(tracker, "pose").serializer_id == 20,
            "Modern pose serializer 20 must update the existing entity pose with source evidence.");
        vector<byte> health{byte{65}, byte{160}, byte{0}, byte{0}};
        tracker.record(metadata(4, protocol, "zombie", "health", "float", health));
        require(tracker.snapshot().entries.front().observations.at("Health").value == "20",
            "Inherited health fields must resolve through each release's metadata layout.");
        tracker.record(metadata(5, protocol, "zombie", "baby", "boolean", {byte{1}}));
        require(meaning(tracker, "baby") == "yes", "Entity-specific age evidence must survive inherited metadata shifts.");
        auto broken = metadata(6, protocol, "zombie", "pose", "pose", {byte{0}});
        broken.original.payload.pop_back();
        tracker.record(broken);
        require(tracker.snapshot().entries.front().pose->stale && tracker.snapshot().entries.front().observations.at("Health").stale,
            "An unterminated metadata packet must invalidate prior semantic observations without applying its prefix.");
        tracker.record(metadata(7, protocol, "zombie", "pose", "int", {byte{0}}));
        require(tracker.snapshot().entries.front().pose->stale && !observation(tracker, "pose").meaning,
            "A matching field with the wrong serializer must retain raw evidence and leave the viewpoint pose stale.");
    }
    EntityTracker modern;
    modern.record(spawn(1, 777, "wolf"));
    modern.record(metadata(2, 777, "wolf", "collar_color", "dye_color", {byte{14}}));
    const auto dye = observation(modern, "collar_color");
    require(dye.serializer_id == 43 && dye.serializer == "dye_color" && !dye.meaning,
        "New dye-color metadata must preserve its exact serializer and raw value when semantic rules are unavailable.");
}

}

int main() {
    try {
        test_bundled_entity_references();
        test_family_flags_and_packed_appearance();
        test_villagers_and_enum_boundaries();
        test_block_and_target_references();
        test_registry_identity_and_lifecycle();
        test_optional_and_configuration_errors();
        test_registry_retention_and_generation_boundaries();
        test_modern_metadata_layouts();
        std::cout << "Entity metadata tests passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
