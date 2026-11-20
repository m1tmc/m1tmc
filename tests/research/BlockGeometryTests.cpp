// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/BlockGeometry.hpp"
#include "protocol/EntityType.hpp"
#include "protocol/BlockState.hpp"
#include "research/EntityGeometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

using m1tmc::test::require;

std::uint16_t state(const m1tmc::BlockStateMapping& mapping, std::string_view name, const std::map<std::string, std::string>& properties = {}) {
    const auto* states = mapping.states(772);
    const auto found = std::find_if(states->begin(), states->end(), [&](const auto& value) {
        if (value.name != name) {
            return false;
        }
        for (const auto& [key, property] : properties) {
            const auto entry = value.properties.find(key);
            if (entry == value.properties.end() || entry->second != property) {
                return false;
            }
        }
        return true;
    });
    require(found != states->end(), "Geometry tests must use verified protocol-772 state identities.");
    return static_cast<std::uint16_t>(found - states->begin());
}

void shapes() {
    const auto mapping = m1tmc::builtin_block_states();
    const auto table = m1tmc::builtin_block_geometry(772, "1.21.8");
    require(table && table->states.size() == mapping->states(772)->size(), "Vanilla shape tables must match every verified state identity.");
    require(!m1tmc::builtin_block_geometry(769) && !m1tmc::builtin_block_geometry(772, "1.21.7"), "Unverified releases must not borrow geometry silently.");
    const auto bottom = state(*mapping, "minecraft:oak_slab", {{"type", "bottom"}, {"waterlogged", "false"}});
    const auto top = state(*mapping, "minecraft:oak_slab", {{"type", "top"}, {"waterlogged", "false"}});
    const auto below_top = m1tmc::intersect_block_outline(table.get(), top, {0, 0, 0}, {-1, 0.25, 0.5}, {1, 0, 0}, 4);
    const auto bottom_hit = m1tmc::intersect_block_outline(table.get(), bottom, {0, 0, 0}, {-1, 0.25, 0.5}, {1, 0, 0}, 4);
    require(!below_top && bottom_hit && bottom_hit->verified && bottom_hit->distance == 1, "Slab targeting must pass through the empty half.");
    for (const auto facing : {"north", "east", "south", "west"}) {
        for (const auto shape : {"straight", "inner_left", "inner_right", "outer_left", "outer_right"}) {
            const auto id = state(*mapping, "minecraft:oak_stairs", {{"facing", facing}, {"shape", shape}, {"half", "bottom"}});
            const auto boxes = table->boxes(table->states[id].outline);
            require(!boxes.empty() && !table->states[id].contextual, "Each stair orientation and corner form must have vanilla state geometry.");
            double volume = 0;
            for (const auto& box : boxes) {
                volume += (box[3] - box[0]) * (box[4] - box[1]) * (box[5] - box[2]);
            }
            const double expected = std::string_view(shape).starts_with("inner") ? 0.875 : std::string_view(shape).starts_with("outer") ? 0.625 : 0.75;
            require(volume == expected, "Stair shapes must preserve the actual occupied volume, not their enclosing cube.");
        }
    }
    const auto snow = state(*mapping, "minecraft:snow", {{"layers", "1"}});
    require(table->boxes(table->states[snow].outline).front()[4] == 0.125 && table->boxes(table->states[snow].collision).empty(),
        "One-layer snow has an outline but no empty-context collision; the two must remain distinct.");
    const auto flower = state(*mapping, "minecraft:dandelion");
    const auto grass = state(*mapping, "minecraft:short_grass");
    require(table->states[flower].outline_offset && !table->states[grass].outline_offset && table->states[grass].offset[0] != 0,
        "Visual model offsets and targeting offsets must remain independent, as sampled from the runtime at different positions.");
    const auto flower_offset = m1tmc::block_geometry_offset(table->states[flower], {0, 0, 0});
    require(flower_offset == std::array<double, 3>{-0.25, 0, -0.25}, "Position-based model/outline offsets must reproduce the runtime reference sample.");
    const auto water = state(*mapping, "minecraft:water", {{"level", "3"}});
    const auto logged = state(*mapping, "minecraft:oak_slab", {{"waterlogged", "true"}});
    require(table->states[water].fluid == 1 && std::abs(table->states[water].fluid_height - 5.0 / 9) < 1e-6 && table->states[logged].fluid == 1,
        "Fluid height and waterlogged presence must come from the state's vanilla fluid definition.");
    const auto fence = state(*mapping, "minecraft:oak_fence", {{"north", "true"}, {"south", "false"}, {"east", "false"}, {"west", "false"}});
    require(!table->states[fence].contextual && table->boxes(table->states[fence].collision).back()[4] == 1.5,
        "Observed fence connections and their taller collision boundary must be retained.");
}

void dataset_versions() {
    const auto blocks = m1tmc::builtin_block_geometry();
    const auto* entities = m1tmc::builtin_entity_geometry_version();
    require(blocks && entities && blocks->version.protocol == 772 && blocks->version.release == "1.21.8" && entities->protocol == 772 &&
            entities->release == "1.21.8",
        "Geometry availability must identify the exact recorded dataset release.");
    require(m1tmc::builtin_block_geometry(772, "1.21.8") == blocks && m1tmc::get_entity_type_dimensions(772, "player", "1.21.8"),
        "Both geometry datasets must accept their recorded protocol and release.");
    const auto reference = m1tmc::get_entity_type_dimensions(772, "player", "1.21.7");
    require(!m1tmc::builtin_block_geometry(772) && reference && m1tmc::get_entity_type_dimensions(772, "player") == reference,
        "An unspecified release may use shared entity dimensions while detailed blocks require an exact release.");
    require(!m1tmc::builtin_block_geometry(772, "1.21.7"), "Detailed block geometry must stay with its exact release.");
    for (const auto release : {"1.21.9", "unknown"}) {
        require(!m1tmc::builtin_block_geometry(772, release) && !m1tmc::get_entity_type_dimensions(772, "player", release),
            "An incompatible or unknown release must not borrow geometry.");
    }
    for (const auto protocol : {-1, 999999}) {
        require(!m1tmc::builtin_block_geometry(protocol) && !m1tmc::get_entity_type_dimensions(protocol, "player"),
            "An unsupported protocol must not resolve geometry.");
    }
    m1tmc::EntityRecord entity;
    entity.protocol = 772;
    entity.type_name = "player";
    require(m1tmc::observed_entity_geometry(entity, "1.21.7") && m1tmc::observed_entity_geometry(entity, "1.21.8"),
        "Each supported release must resolve its own reference entity bounds.");
}

void entities() {
    m1tmc::EntityRecord entity;
    entity.protocol = 772;
    entity.type_name = "player";
    entity.pose = m1tmc::EntityPose{5, 12, false};
    auto geometry = m1tmc::observed_entity_geometry(entity, "1.21.8");
    require(geometry && geometry->height == 1.5 && geometry->adjusted, "Observed crouching must update the reference player height.");
    entity.observations["Scale"] = {"2", "entity_update_attributes", 13, 0, false};
    geometry = m1tmc::observed_entity_geometry(entity, "1.21.8");
    require(geometry && geometry->height == 3 && std::abs(geometry->width - 1.2) < 1e-6, "Observed scale must affect both width and height.");
    entity.observations["Scale"].stale = true;
    require(m1tmc::observed_entity_geometry(entity, "1.21.8")->height == 1.5, "Stale attribute observations must not adjust a reference box.");
    entity.type_name = "armor_stand";
    entity.pose.reset();
    entity.observations["Metadata: client_flags"] = {"16", "entity_metadata", 14, 0, false};
    require(m1tmc::observed_entity_geometry(entity, "1.21.8")->height == 0, "A marker armor stand must not be presented with an invented full-size hitbox.");
    entity.type_name = "interaction";
    entity.observations["Metadata: width"] = {"2.25", "entity_metadata", 15, 0, false};
    entity.observations["Metadata: height"] = {"0.75", "entity_metadata", 15, 0, false};
    geometry = m1tmc::observed_entity_geometry(entity, "1.21.8");
    require(geometry && geometry->width == 2.25 && geometry->height == 0.75, "Interaction entity bounds must use observed dimensions.");
    entity.protocol = 769;
    require(!m1tmc::observed_entity_geometry(entity, "1.21.8"), "Unverified protocols must report missing dimensions rather than reuse a newer release table.");
}

}

int main() {
    if (!m1tmc::builtin_block_geometry()) {
        const auto hit = m1tmc::intersect_block_outline(nullptr, 1, {0, 0, 0}, {-1, 0.25, 0.5}, {1, 0, 0}, 4);
        require(hit && !hit->verified && hit->distance == 1, "Missing geometry must retain an explicitly approximate full-voxel hit.");
        m1tmc::EntityRecord entity;
        entity.protocol = 772;
        entity.type_name = "player";
        entity.observations["Scale"] = {"2", "entity_update_attributes", 1, 0, false};
        require(m1tmc::observed_entity_geometry(entity, "1.21.8") && m1tmc::observed_entity_scale(entity) == 2,
            "Entity dimensions and observed scale must remain available without detailed block geometry.");
        std::puts("PASS: geometry-free fallback. Local-runtime shape integration checks require optional geometry setup.");
        return 0;
    }
    m1tmc::EntityRecord cold;
    cold.protocol = 772;
    cold.type_name = "player";
    cold.observations["Scale"] = {"2", "entity_update_attributes", 1, 0, false};
    const auto cold_bounds = m1tmc::observed_entity_geometry(cold, "1.21.8");
    require(cold_bounds && cold_bounds->height == 3.6 && m1tmc::observed_entity_scale(cold) == 2,
        "Entity dimensions and observed scale must be available independently before the large block catalog is initialized.");
    shapes();
    dataset_versions();
    entities();
}
