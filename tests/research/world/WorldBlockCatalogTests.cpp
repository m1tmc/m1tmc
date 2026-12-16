// SPDX-License-Identifier: MPL-2.0

#include "WorldTrackerTestSupport.hpp"
#include "protocol/BlockState.hpp"

#include <algorithm>

namespace m1tmc::test::world_tracker {

void check_legacy_numeric_identities() {
    const auto mapping = m1tmc::builtin_block_states();

    for (int protocol : {107, 108, 109, 110, 210, 315, 316, 335, 338, 340}) {
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;

        require(
            mapping->states(protocol) &&
            mapping->states(protocol)->size() == 4096 &&
            layout.maximum_state == 8191,
            "Legacy named prefixes and the full 13-bit wire range must remain distinct."
        );

        const auto* granite = mapping->find(protocol, 17);
        const auto* diorite = mapping->find(protocol, 19);

        require(
            granite &&
            diorite &&
            granite->name == "minecraft:stone" &&
            diorite->name == "minecraft:stone" &&
            granite->properties.at("block_id") == "1" &&
            granite->properties.at("metadata") == "1" &&
            diorite->properties.at("metadata") == "3" &&
            *granite != *diorite &&
            !granite->properties.contains("variant"),
            "Metadata must distinguish raw legacy stone variants without inventing flattened names or unavailable properties."
        );
        require(
            mapping->find(protocol, 56 << 4)->name == "minecraft:diamond_ore" &&
            !mapping->find(protocol, 8191) &&
            m1tmc::world_air(0, layout) &&
            m1tmc::world_air(15, layout) &&
            !m1tmc::world_air(16, layout),
            "Legacy ore, unknown raw IDs and air must retain their numeric representation."
        );
        require(!mapping->find(protocol, (253 << 4) | 3) && !mapping->find(protocol, 17, "1.13"), "Unknown registry slots and incompatible release requests must not borrow names.");
    }

    require(
        !mapping->find(107, 213 << 4) &&
        mapping->find(210, 213 << 4)->name == "minecraft:magma" &&
        !mapping->find(210, 218 << 4) &&
        mapping->find(315, 218 << 4)->name == "minecraft:observer" &&
        !mapping->find(315, 251 << 4) &&
        mapping->find(340, (251 << 4) | 14)->name == "minecraft:concrete",
        "Each legacy registry must preserve the actual release additions."
    );
    require(
        mapping->states(107) == mapping->states(108) &&
        mapping->states(107) == mapping->states(110) &&
        mapping->states(315) == mapping->states(316) &&
        mapping->states(335) == mapping->states(338) &&
        mapping->states(338) == mapping->states(340),
        "Verified equivalent legacy release identities must share their mapping storage."
    );

    const auto source = fixture(340);
    WorldTracker tracker;
    seed(tracker, source);

    tracker.record(event(340, "map_chunk", 3, payload(source, "chunk")));

    const auto snapshot = tracker.snapshot("world-connection");

    require(
        snapshot->block(-44, 0, 80) == 8191 &&
        snapshot->block(-47, 0, 80) == 17 &&
        snapshot->block(-46, 0, 80) == 18,
        "Published legacy observations must preserve raw unknown values and distinct metadata cells."
    );

    m1tmc::WorldBlockQuery query;
    query.position = {{-44, 0, 80}};
    query.state = 8191;
    auto matches = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(matches.chunks.size() == 1 && matches.chunks.front()->count == 1, "Unknown legacy states must remain searchable by exact wire value.");

    query.name = "stone";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(matches.chunks.front()->count == 0, "Unknown legacy states must not acquire neighboring names.");

    query.state.reset();
    query.position = {{-47, 0, 80}};
    query.properties["metadata"] = "1";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(matches.chunks.front()->count == 1, "Named legacy searches must honor metadata filters.");

    query.properties["metadata"] = "2";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);

    require(matches.chunks.front()->count == 0, "Distinct metadata must not collapse into one named match.");

    const auto region = m1tmc::summarize_world_region(snapshot, {{-47, 0, 80}, {-44, 0, 80}});

    require(
        region.known == 4 &&
        region.states.at(17) == 1 &&
        region.states.at(18) == 1 &&
        region.states.at(8191) == 1,
        "Region counts must preserve individual metadata and unknown legacy values."
    );

    nlohmann::json table = nlohmann::json::array();

    for (int state = 0; state < 32; ++state) {
        table.push_back({state < 16 ? "minecraft:air" : "minecraft:stone", {{"block_id", std::to_string(state >> 4)}, {"metadata", std::to_string(state & 15)}}});
    }

    table[18] = nullptr;
    nlohmann::json report{
        {"format", 2},
        {"tables", {table}},
        {"releases", {{{"protocol", 107}, {"release", "1.9"}, {"table", 0}}}}
    };
    auto decoded = m1tmc::decode_block_state_reports(report.dump());

    require(
        decoded &&
        decoded->find(107, 17) &&
        !decoded->find(107, 18) &&
        !decoded->find(107, 8191),
        "An incomplete legacy name mapping must preserve explicit unknown slots."
    );

    report["tables"][0][17][1]["metadata"] = "2";

    require(!m1tmc::decode_block_state_reports(report.dump()), "Legacy mapping imports must reject altered numeric source identity.");

    auto modern = m1tmc::test::world::synthetic_block_reports();
    modern["tables"][0][1] = nullptr;

    require(!m1tmc::decode_block_state_reports(modern.dump()), "Sparse legacy mappings must not weaken flattened-table validation.");
}

void check_builtin_block_catalog() {
    const auto bundled = m1tmc::builtin_block_states();

    require(bundled && bundled == m1tmc::builtin_block_states(), "The verified catalog must be available offline and shared without repeated expansion.");
    require(
        bundled->states(769)->size() == 27866 &&
        bundled->states(770)->size() == 27914 &&
        bundled->states(771)->size() == 27946 &&
        bundled->states(772)->size() == 27946,
        "Bundled mappings must cover every state of all verified terrain protocols."
    );
    require(
        bundled->find(769, 4329)->name == "minecraft:diamond_ore" &&
        bundled->find(772, 4338)->name == "minecraft:diamond_ore" &&
        bundled->find(769, 3009)->name == "minecraft:chest" &&
        bundled->find(772, 3018)->name == "minecraft:chest",
        "Block names must resolve using actual per-version IDs."
    );
    require(
        bundled->find(769, 4688)->name == "minecraft:oak_door" &&
        bundled->find(769, 4688)->properties.at("open") == "false" &&
        bundled->find(772, 4697)->properties.at("open") == "false",
        "Actual door states must preserve named properties."
    );
    require(
        bundled->find(769, 4338)->name != "minecraft:diamond_ore" &&
        !bundled->find(3, 4338) &&
        !bundled->find(772, 65535),
        "Unsupported protocols and state IDs must never borrow another release's mapping."
    );

    struct MappingFixture {
        int protocol;
        int maximum;
        int ore;
        int snow;
    };

    for (const auto& item : {
        MappingFixture{773, 29670, 5106, 6718},
        {774, 29670, 5106, 6718},
        {775, 29872, 5307, 6919},
        {776, 32365, 5307, 6919},
        {777, 35722, 6863, 8589}
    }) {
        require(
            bundled->states(item.protocol)->size() == static_cast<std::size_t>(item.maximum + 1) &&
            bundled->find(item.protocol, item.ore)->name == "minecraft:diamond_ore" &&
            bundled->find(item.protocol, item.snow)->properties.at("layers") == "1" &&
            bundled->find(item.protocol, item.maximum)->name == "minecraft:firefly_bush",
            "Modern mappings must preserve registry bounds, shifted identities and integer property values."
        );
    }

    struct HistoricalMapping {
        int protocol;
        int maximum;
        int ore;
        int snow;
        std::string_view last;
    };

    for (const auto& item : {
        HistoricalMapping{393, 8581, 3048, 3415, "minecraft:structure_block"},
        {401, 8598, 3049, 3416, "minecraft:structure_block"},
        {404, 8598, 3049, 3416, "minecraft:structure_block"},
        {477, 11270, 3352, 3919, "minecraft:composter"},
        {480, 11270, 3352, 3919, "minecraft:composter"},
        {485, 11270, 3352, 3919, "minecraft:composter"},
        {490, 11270, 3352, 3919, "minecraft:composter"},
        {498, 11270, 3352, 3919, "minecraft:composter"},
        {573, 11336, 3352, 3919, "minecraft:honeycomb_block"},
        {575, 11336, 3352, 3919, "minecraft:honeycomb_block"},
        {578, 11336, 3352, 3919, "minecraft:honeycomb_block"},
        {735, 17103, 3354, 3921, "minecraft:quartz_bricks"},
        {736, 17103, 3354, 3921, "minecraft:quartz_bricks"},
        {751, 17111, 3354, 3921, "minecraft:quartz_bricks"},
        {753, 17111, 3354, 3921, "minecraft:quartz_bricks"},
        {754, 17111, 3354, 3921, "minecraft:quartz_bricks"},
        {755, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
        {756, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
        {757, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
        {758, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
        {759, 21447, 3608, 4230, "minecraft:reinforced_deepslate"},
        {760, 21447, 3608, 4230, "minecraft:reinforced_deepslate"},
        {761, 23231, 4222, 5606, "minecraft:reinforced_deepslate"},
        {762, 23724, 4270, 5768, "minecraft:decorated_pot"},
        {763, 24134, 4274, 5772, "minecraft:decorated_pot"},
        {764, 24275, 4274, 5772, "minecraft:decorated_pot"},
        {765, 26643, 4274, 5772, "minecraft:trial_spawner"},
        {766, 26683, 4274, 5772, "minecraft:heavy_core"},
        {767, 26683, 4274, 5772, "minecraft:heavy_core"},
        {768, 27317, 4326, 5938, "minecraft:pale_hanging_moss"}
    }) {
        require(
            bundled->states(item.protocol)->size() == static_cast<std::size_t>(item.maximum + 1) &&
            bundled->find(item.protocol, item.ore)->name == "minecraft:diamond_ore" &&
            bundled->find(item.protocol, item.snow)->properties.at("layers") == "1" &&
            bundled->find(item.protocol, item.maximum)->name == item.last,
            "Historical releases must preserve every state range and their exact names and properties."
        );

        const auto& layout = *m1tmc::get_protocol_definition(item.protocol)->chunks;

        require(
            bundled->find(item.protocol, layout.void_air)->name == "minecraft:void_air" &&
            bundled->find(item.protocol, layout.cave_air)->name == "minecraft:cave_air",
            "Air IDs must match each release's observed palette identity."
        );
    }

    require(bundled->states(765, "1.20.3") == bundled->states(765, "1.20.4") && bundled->states(766) == bundled->states(767), "Verified identical historical state tables must share immutable storage.");
    require(
        bundled->states(773) == bundled->states(774) &&
        bundled->find(777, 35000) &&
        !bundled->find(776, 35000),
        "Only equal state tables may share storage; IDs above 32767 must retain their unsigned identity."
    );
    require(!bundled->find(772, 9, "1.21.99") && !bundled->find(769, 9, "1.21.8"), "An explicit unknown or incompatible release must never fall back to protocol-only lookup.");
    require(
        bundled->states(771, "1.21.6") == bundled->states(772, "1.21.7") &&
        bundled->states(772, "1.21.7") == bundled->states(772, "1.21.8"),
        "Verified equal release mappings must share a single immutable runtime table."
    );
}

void check_block_catalog_import_validation() {
    using m1tmc::BlockStateMapping;

    const auto bundled = m1tmc::builtin_block_states();
    auto reports = m1tmc::test::world::synthetic_block_reports();
    const auto decoded = m1tmc::decode_block_state_reports(reports.dump());

    require(decoded.has_value(), "Complete local synthetic reports must import without assuming release equivalence.");

    const auto mapping = std::make_shared<const BlockStateMapping>(*decoded);

    require(
        mapping->states(769) != mapping->states(772) &&
        mapping->find(769, 10) == mapping->find(772, 10) &&
        mapping->find(772, 9) != mapping->find(772, 10) &&
        mapping->find(772, 10)->properties.at("open") == "true",
        "Different tables must share identical states and keep distinct properties for the same block name."
    );

    require(
        mapping->find(769, 9)->name == "minecraft:diamond_ore" &&
        mapping->find(772, 9)->name == "minecraft:oak_door" &&
        mapping->find(772, 9)->properties.at("open") == "false",
        "Equal numeric IDs must retain their exact protocol-specific names and properties."
    );
    require(!mapping->find(773, 9) && !mapping->find(769, 65535), "Missing protocols and invalid state IDs must have no fallback.");
    require(reports["releases"].size() > 3 && bundled->releases.size() == 84, "The catalog must load additional releases without a fixed report count.");

    const auto shared = reports["releases"].back()["table"].get<std::size_t>();
    auto different = reports["tables"][shared];
    different[9][0] = "minecraft:different";
    reports["releases"].back()["table"] = reports["tables"].size();
    reports["tables"].push_back(std::move(different));
    auto divergent = m1tmc::decode_block_state_reports(reports.dump());

    require(
        divergent &&
        !divergent->find(772, 9) &&
        divergent->find(772, 9, "1.21.7")->name == "minecraft:oak_door" &&
        divergent->find(772, 9, "1.21.8")->name == "minecraft:different",
        "Different mappings sharing a protocol require the exact observed release."
    );

    reports["releases"].erase(reports["releases"].size() - 1);
    const auto missing = m1tmc::decode_block_state_reports(reports.dump());

    require(
        missing &&
        !missing->find(772, 9) &&
        missing->find(772, 9, "1.21.7") &&
        !missing->find(772, 9, "1.21.8"),
        "A missing release must not invalidate known mappings or borrow another release's table."
    );

    auto metadata_only = reports;
    metadata_only["releases"].push_back({{"release", "1.21.9"}, {"protocol", 773}, {"table", 0}});
    const auto separate = m1tmc::decode_block_state_reports(metadata_only.dump());

    require(!separate, "A newly supported terrain layout must reject a mismatched block-state table size.");

    reports["releases"][0]["release"] = "1.21.99";

    require(!m1tmc::decode_block_state_reports(reports.dump()), "Unregistered release identities must be rejected.");

    reports = m1tmc::test::world::synthetic_block_reports();
    reports["releases"][0]["table"] = -1;

    require(!m1tmc::decode_block_state_reports(reports.dump()), "Invalid table references must be rejected.");

    reports["releases"][0]["table"] = 0;
    auto duplicate = reports;
    duplicate["releases"].push_back(duplicate["releases"][0]);

    require(!m1tmc::decode_block_state_reports(duplicate.dump()), "Duplicate release definitions must be rejected.");

    auto malformed = reports;
    malformed["tables"][0][9][1]["open"] = 1;

    require(!m1tmc::decode_block_state_reports(malformed.dump()), "Non-text state properties must fail without partial publication.");
    require(!m1tmc::decode_block_state_reports(std::string(64 * 1024 * 1024 + 1, ' ')), "Catalog input must obey its byte bound.");

    reports["tables"][0].erase(3);

    require(!m1tmc::decode_block_state_reports(reports.dump()) && !m1tmc::decode_block_state_reports("{}"), "Incomplete or malformed tables must fail atomically.");
}

}
