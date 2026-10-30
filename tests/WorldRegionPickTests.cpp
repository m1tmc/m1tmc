// SPDX-License-Identifier: MPL-2.0

#include "WorldRegionPickTestSupport.hpp"

#include <cstdio>

namespace {

using m1tmc::WorldBlockPosition;
using m1tmc::WorldBlockRegion;
using m1tmc::WorldPickPhase;
using m1tmc::test::require;
using m1tmc::test::region_pick::Service;
using m1tmc::test::world::block_action;

void check_interactions(int protocol) {
    Service service;
    service.prepare(protocol, false);
    service.send(block_action(protocol, "block_place", 0, {-17, 90, -1}));
    const auto request = service.arm_region();
    const auto before = service.session->snapshot(2).observation_sequence;
    service.send(m1tmc::test::pick::entity_action(protocol, 1));
    service.send(block_action(protocol, "block_dig", 0, {-33, -10, 16}, 1));
    service.send(block_action(protocol, "block_place", 0, {-17, 90, -1}));
    service.send(block_action(protocol, "block_place", 0, {-17, 90, -1}));
    service.send(block_action(protocol, "block_dig", 0, {-33, -10, 16}, 0));
    service.send(block_action(protocol, "block_place", 0, {100, 90, 100}));
    service.wait_observations(7);
    const auto result = service.pick();
    require(result.binding.request == request && result.phase == WorldPickPhase::Observed && result.corners[0] && result.corners[1] &&
            result.corners[0]->position == WorldBlockPosition{-17, 90, -1} && result.corners[1]->position == WorldBlockPosition{-33, -10, 16},
        "Two native decoded block attempts must fill exactly two retained corners without a GUI poll, while entities, dig cancellation and duplicate bursts are ignored.");
    require(result.corners[0]->interaction->sequence > before && result.corners[1]->interaction->sequence > result.corners[0]->interaction->sequence &&
            result.corners[0]->interaction->session == service.session->snapshot(2).identity && result.corners[1]->interaction->kind == "dig_start",
        "Both corners must retain exact ordered connection-bound packet evidence.");
    const auto bounds = WorldBlockRegion::from_corners(result.corners[0]->position, result.corners[1]->position);
    require(bounds.minimum == WorldBlockPosition{-33, -10, -1} && bounds.maximum == WorldBlockPosition{-17, 90, 16} && bounds.volume() == 17u * 101u * 18u,
        "Negative coordinates, elevations and chunk boundaries must retain inclusive region semantics.");
    const auto summary = m1tmc::summarize_world_region(service.terrain(), bounds);
    require(summary.known == 0 && summary.air == 0, "Missing region terrain must remain unknown rather than known air.");
}

void check_cancellation_and_identical() {
    Service service;
    service.prepare(772, false);
    auto request = service.arm_region();
    service.cancel(request);
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_observations(1);
    require(!service.pick().corners[0] && service.pick().phase == WorldPickPhase::Cancelled,
        "Cancellation before the first corner must ignore later observations.");
    request = service.arm_region();
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_corner();
    service.cancel(request);
    service.send(block_action(772, "block_place", 0, {1, 80, 1}));
    service.wait_observations(3);
    require(!service.pick().corners[0] && service.pick().phase == WorldPickPhase::Cancelled,
        "Cancellation after one corner must clear pending coordinates without completing a region.");
    request = service.arm_region();
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_corner();
    service.send(block_action(772, "block_dig", 0, {0, 70, 0}, 0));
    service.wait_observations(5);
    require(service.pick().phase == WorldPickPhase::Waiting && !service.pick().corners[1],
        "Rapid same-block forms must not turn one gesture into a complete region.");
    for (int repeat = 0; repeat < 3; ++repeat) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        service.send(block_action(772, "block_place", 0, {0, 70, 0}));
        service.wait_observations(6 + repeat);
        require(service.pick().phase == WorldPickPhase::Waiting && !service.pick().corners[1],
            "A continuing burst of same-block repeats must not fill the second corner merely because the first-capture window elapsed.");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    const auto result = service.wait_pick();
    require(result.corners[0]->position == result.corners[1]->position &&
            WorldBlockRegion::from_corners(result.corners[0]->position, result.corners[1]->position).volume() == 1,
        "A deliberate repeated corner after duplicate suppression must produce a one-block cuboid.");
}

void check_look_and_mixed() {
    Service service;
    service.prepare(772);
    m1tmc::test::target::load_corridor(service);
    m1tmc::test::target::change_block(service, {253, 131, 80}, 1);
    service.send(m1tmc::test::target::movement(772, "position_look", {-47.5, 130, 80.5}, -90, 0));
    const auto request = service.arm_region();
    const auto looked = m1tmc::target_observed_world(m1tmc::test::target::input(service));
    require(looked.selectable && looked.intersections.front().distance > 300 && service.capture(request, looked, 0),
        "A native decoded distant ray must feed the same first-corner latch beyond normal interaction reach.");
    auto failed = looked;
    failed.selectable = false;
    failed.message = "Unavailable terrain";
    require(!service.capture(request, failed, 1) && service.pick().corners[0]->position == WorldBlockPosition{253, 131, 80} && !service.pick().corners[1],
        "A failed second raycast must preserve the first corner.");
    require(!service.capture(request, looked, 0) && !service.pick().corners[1], "A calculation for an earlier corner stage must not fill the next stage.");
    require(service.capture(request, looked, 1) && service.pick().phase == WorldPickPhase::Observed && !service.pick().corners[0]->interaction &&
            !service.pick().corners[1]->interaction,
        "Two explicit Look target captures may select identical distant corners and retain calculation provenance.");
    auto mixed = service.arm_region();
    require(service.capture(mixed, looked, 0).has_value(), "Mixed capture must accept a looked-at first corner.");
    service.send(block_action(772, "block_place", 0, {-48, 60, 80}));
    require(service.wait_pick().corners[1]->interaction.has_value(), "An interaction must complete a looked-at first corner without returning to Pro.");
    mixed = service.arm_region();
    service.send(block_action(772, "block_place", 0, {-48, 60, 80}));
    service.wait_corner();
    require(service.capture(mixed, looked, 1).has_value(), "A looked-at second corner must complete an interaction first corner.");
    service.arm_region();
    require(!service.capture(mixed, looked, 0) && !service.pick().corners[0], "Old calculation request identities must not affect a replacement capture.");
    auto stale = looked;
    stale.orientation.angles.sequence = 0;
    require(!service.capture(service.pick().binding.request, stale, 0) && !service.pick().corners[0], "Stale viewpoint evidence must not invent a corner.");
}

void check_unloaded_corner() {
    Service service;
    service.prepare(772);
    service.arm_region();
    service.send(block_action(772, "block_place", 0, {-48, 60, 80}));
    const auto first = service.wait_corner();
    std::vector<std::byte> data;
    m1tmc::test::world::fixed(data, 5, 4);
    m1tmc::test::world::fixed(data, static_cast<std::uint32_t>(-3), 4);
    service.send(m1tmc::test::world::event(772, "unload_chunk", 0, data));
    service.wait_world(service.session->snapshot(2).observation_sequence);
    service.send(block_action(772, "block_place", 0, {-32, 80, 96}));
    const auto result = service.wait_pick();
    require(result.corners[0]->position == first.corners[0]->position && result.corners[1]->position == WorldBlockPosition{-32, 80, 96} &&
            !service.terrain()->block(-48, 60, 80),
        "Unloading the first corner's chunk must preserve its coordinates without claiming its current state is known.");
}

void check_lifecycle() {
    Service service;
    service.prepare(772, false);
    service.arm_region();
    service.send(block_action(772, "block_place", 0, {-30000000, -64, -30000000}));
    service.wait_corner();
    service.send(block_action(772, "block_place", 0, {30000000, 319, 30000000}));
    const auto large = service.wait_pick();
    const auto bounds = WorldBlockRegion::from_corners(large.corners[0]->position, large.corners[1]->position);
    require(bounds.volume() && *bounds.volume() > 1000000000000000000ULL, "Very large cuboids must remain a pair of bounds rather than enumerated cells.");
    service.arm_region();
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_corner();
    service.change_dimension("minecraft:the_nether");
    require(service.pick().phase == WorldPickPhase::Cancelled && !service.pick().corners[0], "World changes must invalidate both pending corner identities.");
    service.arm_region();
    service.stop_proxy();
    require(service.pick().phase == WorldPickPhase::Cancelled, "Shutdown must cancel staged capture before queued callbacks drain.");
}

}

int main() {
    try {
        for (const int protocol : {769, 770, 771, 772}) {
            check_interactions(protocol);
        }
        check_cancellation_and_identical();
        check_look_and_mixed();
        check_unloaded_corner();
        check_lifecycle();
        std::puts("PASS: native observations and raycasting to bounded staged corners, provenance, normalized bounds and lifecycle isolation");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
