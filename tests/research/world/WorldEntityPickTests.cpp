// SPDX-License-Identifier: MPL-2.0

#include "WorldEntityPickTestSupport.hpp"
#include "WorldMousePickTestSupport.hpp"

#include <cmath>
#include <cstdio>

namespace {

using m1tmc::test::require;
using namespace m1tmc::test::entity_pick;

void check_repeated_selection_and_lifetimes() {
    Service service;
    service.prepare_scene();
    const auto request = service.arm_entity();
    const auto first = service.click(1);
    const auto second = service.click(2, 132.5);

    require(
        first.selectable &&
        second.selectable &&
        first.intersections.front().entity->id == 43 &&
        second.intersections.front().entity->id == 44 &&
        std::abs(first.intersections.front().distance - 300) < 1e-8,
        "Actual captured cameras must intersect release-compatible observed entity boxes hundreds of blocks away at the box entrance."
    );
    require(!service.click(3, 400).selectable, "Missing terrain and absent targets must be unavailable.");

    service.click(4);
    auto state = service.pick();

    require(
        state.binding.request == request &&
        state.client_input &&
        state.phase == m1tmc::WorldPickPhase::Waiting &&
        state.client_inputs.size() == 4 &&
        state.client_inputs[0].target->intersections.front().entity->id == 43 &&
        state.client_inputs[1].target->intersections.front().entity->id == 44 &&
        !state.client_inputs[2].target->selectable,
        "Rapid successful and failed attempts must retain order without rearming or overwriting an intermediate selection."
    );

    service.acknowledge_selections(request + 1, 4);

    require(service.pick().client_inputs.size() == 4, "Foreign acknowledgements must not consume this request.");

    service.acknowledge_selections(request, 2);

    require(service.pick().client_inputs.size() == 2, "Only delivered attempts may leave the bounded queue.");

    const auto old = first.intersections.front().entity->lifetime;

    service.send(remove(43));
    service.send(spawn(43, "zombie", {253, 131, 80.5}));
    service.wait_activity();
    state = service.pick();

    require(!state.client_inputs.back().target->selectable && state.client_inputs.back().target->intersections.front().entity->lifetime == old, "Removal and runtime ID reuse must invalidate queued targets without redirecting their lifetime identity.");

    const auto replacement = service.click(5);

    require(
        replacement.selectable &&
        replacement.intersections.front().entity->lifetime != old &&
        service.pick().client_input,
        "A later explicit click must select the new observed lifetime while keeping the same mode armed."
    );

    auto stale = replacement;

    auto foreign = std::make_shared<m1tmc::WorldSnapshot>(*stale.source);
    foreign->session = "unrelated-session";
    stale.source = foreign;

    require(!service.client_click(6, stale), "Stale sessions must never contribute an entity selection.");

    service.disarm_client(request);

    require(!service.client_click(6, replacement) && service.pick().phase == m1tmc::WorldPickPhase::Disarming, "Disarming must consume no further selection events before acknowledgement.");

    service.cancel(request);

    require(!service.client_click(7, replacement), "Confirmed disable must reject delayed observations.");

    service.arm_entity();
    service.click(8);
    service.change_dimension("minecraft:the_nether");

    require(service.pick().phase == m1tmc::WorldPickPhase::Cancelled && service.pick().client_inputs.empty(), "Dimension boundaries must invalidate queued entity ownership.");
}

void check_nearest_and_occlusion() {
    Service service;
    service.prepare_scene();

    service.send(spawn(44, "zombie", {237, 131, 80.5}));
    service.wait_activity();
    auto current = input(service);
    auto result = m1tmc::target_observed_world(current);

    require(
        result.selectable &&
        result.intersections.front().entity->id == 44 &&
        std::abs(result.intersections.front().distance - 284) < 1e-8,
        "The nearest box entrance must win rather than entity iteration order or center distance."
    );

    auto closer_entity = current.observed.entities.front();
    closer_entity.id = 60;
    closer_entity.position->x = 100;
    closer_entity.dimensions = std::array<double, 2>{1, 1};
    auto wide = closer_entity;
    wide.id = 61;
    wide.position->x = 101;
    wide.dimensions = std::array<double, 2>{5, 1};
    current.observed.entities = {closer_entity, wide};
    result = m1tmc::target_observed_world(current);

    require(
        result.selectable &&
        result.intersections.front().entity->id == 61 &&
        std::abs(result.intersections.front().distance - 146) < 1e-8,
        "A farther center with a nearer scaled box surface must win at the exact intersection distance."
    );

    current.observed.entities[1] = closer_entity;
    current.observed.entities[1].id = 61;

    require(!m1tmc::target_observed_world(current).selectable, "Equal hitbox intersections must remain explicitly ambiguous.");

    current.observed.entities = {closer_entity};
    current.observed.entities[0].dimensions.reset();

    require(!m1tmc::target_observed_world(current).selectable, "Unknown hitboxes must never be replaced by a generic position cube.");

    current = input(service);

    auto wrong_release = std::make_shared<m1tmc::WorldSnapshot>(*current.source);
    wrong_release->release = "1.21.7";
    current.source = wrong_release;

    require(!m1tmc::target_observed_world(current).selectable, "Dimensions must not cross release boundaries.");

    m1tmc::test::target::change_block(service, {100, 131, 80}, 1);

    require(!m1tmc::target_observed_world(input(service)).selectable, "A nearer observed solid outline must occlude the entity.");

    m1tmc::test::target::change_block(service, {100, 131, 80}, 9);

    require(!m1tmc::target_observed_world(input(service)).selectable, "An unresolved nearer block outline must withhold a distant entity target.");

    m1tmc::test::target::change_block(service, {100, 131, 80}, 0);

    require(m1tmc::target_observed_world(input(service)).selectable, "Observed air must restore a reliable entity target.");

    std::vector<std::byte> data;
    m1tmc::test::world::fixed(data, 5, 4);
    m1tmc::test::world::fixed(data, 0, 4);

    service.send(m1tmc::test::world::event(772, "unload_chunk", 0, data));
    service.wait_world(service.session->snapshot(2).observation_sequence);
    result = m1tmc::target_observed_world(input(service));

    require(!result.selectable && result.first_unknown, "A missing nearer terrain column must never be treated as clear line of sight.");
}

void check_adjusted_geometry() {
    Service service;
    service.prepare_scene();

    service.send(remove(43));
    service.send(remove(44));
    service.send(spawn(45, "player", {253, 131, 80.5}));
    service.send(m1tmc::test::target::pose(772, 45, 5));
    service.send(scale(45, 2));

    auto current = input(service, 133.5);

    require(
        current.observed.entities.size() == 1 &&
        current.observed.entities.front().dimensions == std::array<double, 2>{2, 3} &&
        m1tmc::target_observed_world(current).selectable,
        "Actual pose and scale packets must feed the shared dimension calculation and captured-camera intersection."
    );
    require(!m1tmc::target_observed_world(input(service, 134.1)).selectable, "A ray above the adjusted box must miss rather than select a generic proxy.");

    auto selected = m1tmc::target_observed_world(current);

    service.send(m1tmc::test::target::pose(772, 45, 3));

    require(!m1tmc::world_target_unavailable(selected, input(service, 133.5)).empty(), "A shape change during calculation must invalidate the old target.");

    auto malformed = scale(45, 2);
    malformed.original.payload.pop_back();

    service.send(malformed);

    current = input(service);

    require(!current.observed.entities.front().geometry_supported && !m1tmc::target_observed_world(current).selectable, "A stale scale observation must withhold direct selection rather than silently reverting to a default hitbox.");

    service.send(scale(45, 2));
    service.send(m1tmc::test::target::pose(772, 45, 30));

    require(!m1tmc::target_observed_world(input(service)).selectable, "An unsupported observed pose must not use a standing fallback hitbox.");

    service.send(remove(45));
    service.send(spawn(46, "zombie", {253, 131, 80.5}));
    service.send(metadata(46, "zombie", "baby", 8, {std::byte{1}}));
    service.send(scale(46, 2));

    current = input(service);

    require(current.observed.entities.front().dimensions == std::array<double, 2>{1, 1} && m1tmc::target_observed_world(current).selectable, "Observed baby scaling and scale attributes must compose through the existing geometry owner.");

    service.send(remove(46));
    service.send(spawn(47, "armor_stand", {253, 131, 80.5}));
    service.send(metadata(47, "armor_stand", "client_flags", 0, {std::byte{16}}));

    require(!m1tmc::target_observed_world(input(service)).selectable, "Marker armor stands with zero-sized boxes must remain ineligible.");

    service.send(spawn(48, "zombie", {253, 131, 80.5}));
    service.send(metadata(48, "zombie", "health", 3, {std::byte{0}}));

    current = input(service);

    require(!m1tmc::target_observed_world(current).selectable, "An unreadable metadata update must not establish a default hitbox when no earlier shape fields were retained.");
}

void check_backpressure() {
    Service service;
    service.prepare_scene();
    const auto request = service.arm_entity();
    const auto result = m1tmc::target_observed_world(input(service));
    m1tmc::WorldActivity activity({.client_inputs = 2});
    auto binding = service.binding();
    binding.request = request;
    binding.entity = true;
    binding.persistent_input = true;

    require(activity.arm_pick(binding).has_value(), "The bounded entity request must arm.");

    activity.set_client_input(request, true);

    require(activity.capture_client_target(request, 1, result) && activity.capture_client_target(request, 2, result), "Available queue capacity must preserve both attempts.");
    require(
        !activity.capture_client_target(request, 3, result) &&
        activity.pick_snapshot().client_inputs.size() == 2 &&
        activity.pick_snapshot().phase == m1tmc::WorldPickPhase::Unavailable,
        "Saturation must stop explicitly while retaining earlier attempts for honest feedback."
    );
}

void check_mixed_selection() {
    Service service;
    service.prepare_scene();
    const m1tmc::WorldBlockPosition position = {250, 131, 80};
    m1tmc::test::target::change_block(service, position, 1);
    auto binding = service.binding();
    binding.block_or_entity = true;
    binding.persistent_input = true;
    const auto request = service.arm(binding);

    service.send(m1tmc::test::pick::entity_action(772, 1));
    service.wait_activity();
    require(service.pick().phase == m1tmc::WorldPickPhase::Waiting && !service.pick().target, "Packet interactions before capture acknowledgement must leave mixed selection waiting.");

    auto current = input(service);
    current.require_client_hit = true;
    current.entities_only = false;
    current.client_camera->origin = {249, 131.5, 80.5};
    const auto selected = std::ranges::find(current.observed.entities, 43, &m1tmc::TargetEntity::id);
    require(current.observed.player && selected != current.observed.entities.end() && selected->position, "The fixture must retain the local player and the selected entity lifetime.");

    m1tmc::ClientTarget hit;
    hit.kind = m1tmc::ClientTargetKind::Entity;
    hit.player_id = current.observed.player->id;
    hit.entity_id = selected->id;
    hit.entity_lifetime = selected->lifetime;
    hit.world_sequence = current.observed.world_sequence;
    hit.point = {253, 131.5, 80.5};
    current.client_target = hit;
    const auto entity = m1tmc::target_observed_world(current);

    hit.kind = m1tmc::ClientTargetKind::Block;
    hit.block = position;
    hit.point = {250, 131.5, 80.5};
    current.client_target = hit;
    const auto block = m1tmc::target_observed_world(current);
    require(entity.client_confirmed && block.client_confirmed && service.client_click(1, entity) && service.client_click(2, block), "Both exact hit types must share one request.");

    ++selected->position->sequence;
    require(m1tmc::world_target_unavailable(entity, current).empty(), "A moving entity keeps its authenticated hit while its lifetime is current.");
    ++current.observed.player->lifetime;
    require(!m1tmc::world_target_unavailable(entity, current).empty(), "A player respawn invalidates the previous click context.");

    service.send(remove(hit.entity_id));
    service.send(spawn(hit.entity_id, "zombie", {253, 131, 80.5}));
    service.wait_activity();
    const auto queued = service.pick().client_inputs;
    require(
        queued.size() == 2 &&
        !queued.front().target->selectable &&
        queued.front().target->intersections.front().entity->lifetime == hit.entity_lifetime &&
        queued.back().target->selectable &&
        queued.back().target->intersections.front().block == position,
        "Reusing an entity ID must invalidate only the queued hit on the old lifetime."
    );

    m1tmc::test::target::change_block(service, {251, 131, 80}, 1);
    require(m1tmc::same_client_target_terrain(block, *service.terrain()), "An unrelated block change in the same chunk must preserve the exact hit.");
    m1tmc::test::target::change_block(service, position, 0);
    require(!m1tmc::same_client_target_terrain(block, *service.terrain()), "Changing the selected block must invalidate its original state.");

    m1tmc::WorldActivity activity({.client_inputs = 2});
    binding.request = request;
    binding.region = true;
    require(!activity.arm_pick(binding), "Region capture cannot share a mixed target request.");
    binding.region = false;
    require(activity.arm_pick(binding).has_value(), "The bounded mixed selection request must arm.");
    activity.set_client_input(request, true);
    require(activity.capture_client_target(request, 1, block) && activity.capture_client_target(request, 2, block), "Both mixed attempts must fit the queue.");
    require(
        !activity.capture_client_target(request, 3, block) &&
        activity.pick_snapshot().client_inputs.size() == 2 &&
        activity.pick_snapshot().phase == m1tmc::WorldPickPhase::Unavailable,
        "A full mixed queue preserves earlier attempts and stops capture."
    );

    ++binding.request;
    require(activity.arm_pick(binding).has_value(), "A fresh request must recover from backpressure.");
    activity.set_client_input(binding.request, true);
    require(
        activity.capture_client_target(binding.request, 4, block) &&
        !activity.capture_client_target(binding.request, 6, block) &&
        activity.pick_snapshot().phase == m1tmc::WorldPickPhase::Unavailable,
        "A missing click between mixed targets must stop the request."
    );

    ++binding.request;
    require(activity.arm_pick(binding).has_value(), "A fresh request must recover from a sequence gap.");
    activity.set_client_input(binding.request, true, false, 1);
    require(activity.pick_snapshot().phase == m1tmc::WorldPickPhase::Unavailable, "An agent-reported dropped click must stop mixed capture.");
}

}

int main() {
    try {
        m1tmc::test::MousePickGeometry geometry;
        check_repeated_selection_and_lifetimes();
        check_nearest_and_occlusion();
        check_adjusted_geometry();
        check_backpressure();
        check_mixed_selection();
        std::puts("PASS: persistent captured-camera entity selection, adjusted hitboxes, occlusion, ordered delivery and lifetime isolation");

        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
