// SPDX-License-Identifier: MPL-2.0

#include "WorldMousePickTestSupport.hpp"
#include "WorldRegionPickTestSupport.hpp"
#include "WorldRayTestSupport.hpp"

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

    require(
        result.binding.request == request &&
        result.phase == WorldPickPhase::Observed &&
        result.corners[0] &&
        result.corners[1] &&
        result.corners[0]->position == WorldBlockPosition{-17, 90, -1} &&
        result.corners[1]->position == WorldBlockPosition{-33, -10, 16},
        "Two native decoded block attempts must fill exactly two retained corners without a GUI poll, while entities, dig cancellation and duplicate bursts are ignored."
    );
    require(
        result.corners[0]->interaction->sequence > before &&
        result.corners[1]->interaction->sequence > result.corners[0]->interaction->sequence &&
        result.corners[0]->interaction->session == service.session->snapshot(2).identity &&
        result.corners[1]->interaction->kind == "dig_start",
        "Both corners must retain exact ordered connection-bound packet evidence."
    );

    const auto bounds = WorldBlockRegion::from_corners(result.corners[0]->position, result.corners[1]->position);

    require(
        bounds.minimum == WorldBlockPosition{-33, -10, -1} &&
        bounds.maximum == WorldBlockPosition{-17, 90, 16} &&
        bounds.volume() == 17u * 101u * 18u,
        "Negative coordinates, elevations and chunk boundaries must retain inclusive region semantics."
    );

    const auto summary = m1tmc::summarize_world_region(service.terrain(), bounds);

    require(summary.known == 0 && summary.air == 0, "Missing region terrain must remain unknown rather than known air.");
}

void check_persistent_mouse_regions() {
    Service service;
    service.prepare(772, true, true);
    m1tmc::test::target::load_corridor(service);
    m1tmc::test::target::change_block(service, {253, 131, 80}, 1);
    m1tmc::test::target::change_block(service, {237, 132, 80}, 1);
    auto binding = service.binding();
    binding.region = true;
    binding.persistent_input = true;
    const auto request = service.arm(binding);
    const auto ray = [&](double height) {
        auto input = m1tmc::test::target::input(service);
        input.client_camera = m1tmc::ClientCamera{{-47.5, height, 80.5}, {1, 0, 0}};

        return m1tmc::target_observed_world(input);
    };
    const auto first = ray(131.5);
    const auto second = ray(132.5);

    require(
        first.selectable &&
        second.selectable &&
        first.intersections.front().distance > 300 &&
        second.intersections.front().distance > 280,
        "Captured cameras must use the existing release-aware raycaster for two distant blocks: " + first.message + " / " + second.message
    );

    for (std::uint64_t sequence : {1, 2, 3, 4}) {
        require(service.client_click(sequence, sequence % 2 ? first : second), "Each ordered click must reach persistent region capture.");
    }

    auto result = service.pick();

    require(
        result.phase == WorldPickPhase::Waiting &&
        result.client_input &&
        !result.corners[0] &&
        result.completed_regions.size() == 2,
        "Four clicks without a UI poll must queue two complete regions and reset pending corners without rearming."
    );

    for (const auto& completed : result.completed_regions) {
        require(completed.corners[0]->position == WorldBlockPosition{253, 131, 80} &&
            completed.corners[1]->position == WorldBlockPosition{237, 132, 80} &&
            completed.corners[0]->chunk_lifetime &&
            completed.corners[0]->state == 1 &&
            completed.corners[0]->client_camera,
            "Every queued pair must retain its ordered coordinates and release-specific geometry ownership."
        );
    }

    service.acknowledge_selections(request + 1, 4);

    require(service.pick().completed_regions.size() == 2, "Foreign acknowledgements must not discard pending completions.");

    service.acknowledge_selections(request, 2);

    require(service.pick().completed_regions.size() == 1 && service.pick().completed_regions.front().input_sequence == 4, "Acknowledging the first region must retain the second ordered completion.");
    require(service.client_click(5, first) && service.client_click(6, first), "Distinct clicks on the same block must both be accepted.");

    result = service.pick();
    const auto& identical = result.completed_regions.back();

    require(WorldBlockRegion::from_corners(identical.corners[0]->position, identical.corners[1]->position).volume() == 1, "Direct mouse clicks must bypass the packet duplicate-interaction heuristic.");
    require(service.client_click(7, second), "The next click must begin another pair.");

    const auto failed = ray(400.5);

    require(
        !failed.selectable &&
        service.client_click(8, failed) &&
        service.pick().corners[0]->position == WorldBlockPosition{237, 132, 80} &&
        !service.pick().corners[1] &&
        service.pick().completed_regions.back().input_sequence == 6,
        "Unavailable terrain must leave the current stage and previous completed region intact."
    );
    require(!service.capture(request, first, 1), "Observed look must not interfere with active mouse capture.");

    auto foreign = std::make_shared<m1tmc::WorldSnapshot>(*first.source);
    auto stale = first;
    stale.source = foreign;

    for (int boundary = 0; boundary < 4; ++boundary) {
        *foreign = *first.source;

        if (boundary == 0) {
            foreign->session = "replacement";
        } else if (boundary == 1) {
            ++foreign->protocol_generation;
        } else if (boundary == 2) {
            ++foreign->dimension_sequence;
        } else {
            ++foreign->loss_epoch;
        }

        require(!service.client_click(9, stale) && service.pick().input_sequence == 8, "Source, dimension and continuity changes must never contribute the next corner.");
    }

    m1tmc::test::target::change_block(service, {237, 132, 80}, 0);
    const auto changed = ray(132.5);

    require(
        !changed.selectable &&
        service.client_click(9, changed) &&
        service.pick().corners[0]->position == WorldBlockPosition{237, 132, 80},
        "A changed block must be recast from current terrain without inventing a second corner or rewriting frozen coordinates."
    );

    service.disarm_client(request);

    require(!service.client_click(10, first), "Disarming must reject late clicks even while input consumption remains acknowledged.");

    service.cancel(request);

    require(!service.client_click(11, first), "Cancelled requests must reject late observations.");
}

void check_region_backpressure() {
    auto source = m1tmc::test::target::air_world(0, 2);
    source->release = "1.21.8";
    m1tmc::test::target::block(*source, {20, 1, 0});
    auto input = m1tmc::test::target::ray(source);
    input.client_camera = m1tmc::ClientCamera{{0.5, 1.5, 0.5}, {1, 0, 0}};
    const auto target = m1tmc::target_observed_world(input);
    m1tmc::WorldActivityLimits limits;
    limits.completed_regions = 2;
    m1tmc::WorldActivity activity(limits);
    m1tmc::WorldPickBinding binding{
        1,
        source->session,
        source->protocol,
        source->protocol_generation,
        source->world_name,
        source->dimension_sequence,
        source->loss_epoch
    };
    binding.region = true;
    binding.persistent_input = true;

    require(activity.arm_pick(binding).has_value(), "The bounded capture fixture must arm.");

    activity.set_client_input(1, true);

    for (std::uint64_t sequence = 1; sequence <= 5; ++sequence) {
        require(activity.capture_client_target(1, sequence, target), "Available queue capacity must retain ordered corners.");
    }

    require(
        !activity.capture_client_target(1, 6, target) &&
        activity.pick_snapshot().phase == WorldPickPhase::Unavailable &&
        activity.pick_snapshot().completed_regions.size() == 2 &&
        activity.pick_snapshot().message.find("queue is full") != std::string::npos,
        "Overflow must stop explicitly without overwriting any earlier completion or allowing further selection."
    );

    binding.request = 2;

    require(activity.arm_pick(binding).has_value(), "An explicit fresh request must reset backpressure state.");

    activity.set_client_input(2, true);

    require(activity.capture_client_target(2, 7, target), "A fresh request must accept corner A.");
    require(
        !activity.capture_client_target(2, 9, target) &&
        activity.pick_snapshot().phase == WorldPickPhase::Unavailable &&
        activity.pick_snapshot().message.find("sequence gap") != std::string::npos,
        "A missing ordered observation must stop capture without completing a pair from nonadjacent clicks."
    );

    binding.request = 3;

    require(activity.arm_pick(binding).has_value(), "A fresh request must permit input-loss testing.");

    activity.set_client_input(3, true);

    require(activity.capture_client_target(3, 10, target), "The input-loss fixture must capture corner A.");

    activity.set_client_input(3, true, false, 1);

    require(activity.pick_snapshot().phase == WorldPickPhase::Unavailable && !activity.capture_client_target(3, 12, target), "Reported input loss must stop region capture before subsequent clicks can bridge the missing corner.");
}

void check_cancellation() {
    Service service;
    service.prepare(772, false);
    auto request = service.arm_region();

    service.cancel(request);
    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_observations(1);

    require(!service.pick().corners[0] && service.pick().phase == WorldPickPhase::Cancelled, "Cancellation before the first corner must ignore later observations.");

    request = service.arm_region();

    service.send(block_action(772, "block_place", 0, {0, 70, 0}));
    service.wait_corner();

    service.cancel(request);
    service.send(block_action(772, "block_place", 0, {1, 80, 1}));
    service.wait_observations(3);

    require(!service.pick().corners[0] && service.pick().phase == WorldPickPhase::Cancelled, "Cancellation after one corner must clear pending coordinates without completing a region.");
}

void check_pending_mouse_region() {
    m1tmc::WorldActivity activity;
    m1tmc::WorldTracker tracker({}, [&](const m1tmc::WorldBlockObservation& observed) {
        activity.record(observed);
    });
    const auto fixture = m1tmc::test::world::fixture(772);
    tracker.record(m1tmc::test::world::registry(772, m1tmc::test::world::payload(fixture, "registry")));
    tracker.record(m1tmc::test::world::event(772, "login", 2, m1tmc::test::world::payload(fixture, "login")));
    const auto source = tracker.snapshot("world-connection");

    require(source && source->dimension.available, "The mouse fixture must decode its actual world identity.");

    m1tmc::WorldPickBinding binding{1, source->session, source->protocol, source->protocol_generation, source->world_name, source->dimension_sequence, source->loss_epoch, source->observation_sequence};
    binding.region = true;

    binding.persistent_input = true;

    require(activity.arm_pick(binding).has_value(), "Arm persistent region input before the first heartbeat.");
    tracker.record(block_action(772, "block_place", 3, {0, 70, 0}));
    require(!activity.pick_snapshot().corners[0], "Gameplay before confirmation must not supply a mouse corner.");

    activity.set_client_input(binding.request, true);
    activity.set_client_input(binding.request, false);
    tracker.record(block_action(772, "block_dig", 4, {0, 70, 0}));
    tracker.record(block_action(772, "block_place", 5, {1, 70, 0}));

    const auto waiting = activity.pick_snapshot();
    require(!waiting.corners[0] && waiting.phase == WorldPickPhase::Waiting, "Normal gameplay during lease loss must never complete a persistent selection.");
}

void check_identical_interaction_timestamps() {
    for (const std::int64_t pause : {249999, 250000, 260000}) {
        m1tmc::WorldActivity activity;
        m1tmc::WorldTracker tracker({}, [&](const m1tmc::WorldBlockObservation& observed) {
            activity.record(observed);
        });
        const auto fixture = m1tmc::test::world::fixture(772);
        tracker.record(m1tmc::test::world::registry(772, m1tmc::test::world::payload(fixture, "registry")));
        tracker.record(m1tmc::test::world::event(772, "login", 2, m1tmc::test::world::payload(fixture, "login")));
        const auto source = tracker.snapshot("world-connection");

        require(source && source->dimension.available, "The timestamp fixture must decode its actual world identity.");

        m1tmc::WorldPickBinding binding{1, source->session, source->protocol, source->protocol_generation, source->world_name, source->dimension_sequence, source->loss_epoch, source->observation_sequence};
        binding.region = true;

        require(activity.arm_pick(binding).has_value(), "The timestamp fixture must arm against the decoded world.");

        auto sequence = source->observation_sequence;
        const auto record = [&](std::int64_t elapsed, const std::string& kind = "block_place") {
            auto event = block_action(772, kind, ++sequence, {0, 70, 0});
            event.elapsed_us = elapsed;
            event.timestamp_unix_us = 1700000000000000 + elapsed;
            tracker.record(event);
            const auto history = activity.snapshot(source->session, source->protocol_generation);

            require(history && history->entries.back().sequence == sequence && history->entries.back().elapsed_us == elapsed, "Decoded interactions must retain their exact observation time and input order.");
        };

        record(0);
        record(1000, "block_dig");

        require(activity.pick_snapshot().phase == WorldPickPhase::Waiting && !activity.pick_snapshot().corners[1], "Rapid same-block forms must not turn one gesture into a complete region.");

        for (const std::int64_t elapsed : {151000, 301000, 451000}) {
            record(elapsed);
            const auto result = activity.pick_snapshot();

            require(result.phase == WorldPickPhase::Waiting && !result.corners[1], "A continuing burst of same-block repeats must not fill the second corner merely because the first-capture window elapsed.");
            require(result.corners[0]->interaction->elapsed_us == 0, "Suppressed repeats must preserve the first corner's original evidence.");
        }

        auto elapsed = 451000 + pause;
        record(elapsed);

        if (pause < 250000) {
            require(activity.pick_snapshot().phase == WorldPickPhase::Waiting && !activity.pick_snapshot().corners[1], "A repeat just inside the window from the latest interaction must remain suppressed.");

            elapsed += 250000;
            record(elapsed);
        }

        const auto result = activity.pick_snapshot();

        require(
            result.phase == WorldPickPhase::Observed &&
            result.corners[0] &&
            result.corners[1] &&
            result.corners[0]->position == result.corners[1]->position &&
            result.corners[1]->interaction->elapsed_us == elapsed &&
            result.corners[1]->interaction->sequence == sequence &&
            WorldBlockRegion::from_corners(result.corners[0]->position, result.corners[1]->position).volume() == 1,
            "A deliberate repeated corner at or after the suppression boundary must produce a one-block cuboid with ordered evidence."
        );
    }
}

void check_look_and_mixed() {
    Service service;
    service.prepare(772);
    m1tmc::test::target::load_corridor(service);
    m1tmc::test::target::change_block(service, {253, 131, 80}, 1);

    service.send(m1tmc::test::target::movement(772, "position_look", {-47.5, 130, 80.5}, -90, 0));
    const auto request = service.arm_region();
    const auto looked = m1tmc::target_observed_world(m1tmc::test::target::input(service));

    require(
        looked.selectable &&
        looked.intersections.front().distance > 300 &&
        service.capture(request, looked, 0),
        "A native decoded distant ray must feed the same first-corner latch beyond normal interaction reach."
    );

    auto failed = looked;
    failed.selectable = false;
    failed.message = "Unavailable terrain";

    require(
        !service.capture(request, failed, 1) &&
        service.pick().corners[0]->position == WorldBlockPosition{253, 131, 80} &&
        !service.pick().corners[1],
        "A failed second raycast must preserve the first corner."
    );
    require(!service.capture(request, looked, 0) && !service.pick().corners[1], "A calculation for an earlier corner stage must not fill the next stage.");
    require(
        service.capture(request, looked, 1) &&
        service.pick().phase == WorldPickPhase::Observed &&
        !service.pick().corners[0]->interaction &&
        !service.pick().corners[1]->interaction,
        "Two explicit Look target captures may select identical distant corners and retain calculation provenance."
    );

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

    require(
        result.corners[0]->position == first.corners[0]->position &&
        result.corners[1]->position == WorldBlockPosition{-32, 80, 96} &&
        !service.terrain()->block(-48, 60, 80),
        "Unloading the first corner's chunk must preserve its coordinates without claiming its current state is known."
    );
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
        m1tmc::test::MousePickGeometry geometry;

        for (const int protocol : {769, 770, 771, 772}) {
            check_interactions(protocol);
        }

        check_persistent_mouse_regions();
        check_region_backpressure();
        check_cancellation();
        check_pending_mouse_region();
        check_identical_interaction_timestamps();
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
