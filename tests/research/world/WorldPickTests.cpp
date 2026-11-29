// SPDX-License-Identifier: MPL-2.0

#include "WorldTargetTestSupport.hpp"
#include "WorldRayTestSupport.hpp"

#include <cstdio>

namespace {

using m1tmc::WorldPickPhase;
using m1tmc::test::require;
using m1tmc::test::pick::entity_action;
using m1tmc::test::pick::Service;
using m1tmc::test::pick::spawn;
using m1tmc::test::world::block_action;

void check_persistent_client_blocks() {
    using namespace m1tmc::test::target;

    auto source = air_world(0, 2);
    block(*source, {20, 1, 0});
    auto input = ray(source);
    input.client_camera = m1tmc::ClientCamera{{0.5, 1.62, 0.5}, {1, 0, 0}};
    auto result = m1tmc::target_observed_world(input);
    m1tmc::WorldActivity activity;
    m1tmc::WorldPickBinding binding{
        1,
        source->session,
        source->protocol,
        source->protocol_generation,
        source->world_name,
        source->dimension_sequence,
        source->loss_epoch
    };
    binding.persistent_input = true;

    require(activity.arm_pick(binding).has_value(), "Persistent block capture must use the established world-pick binding.");
    require(!activity.capture_client_target(1, 1, result), "Unacknowledged instrumentation must not deliver captured clicks.");

    activity.set_client_input(1, true);

    for (std::uint64_t sequence : {1, 2, 3}) {
        require(activity.capture_client_target(1, sequence, result), "Each fresh client click must update the same request without rearming.");

        const auto state = activity.pick_snapshot();

        require(
            state.phase == WorldPickPhase::Waiting &&
            state.client_input &&
            state.input_sequence == sequence &&
            state.client_target,
            "Successful and unknown-geometry targets must preserve armed capture."
        );
    }

    require(!activity.capture_client_target(1, 2, result) && !activity.capture_client_target(99, 4, result), "Replayed clicks and stale requests must be rejected.");

    auto foreign = std::make_shared<m1tmc::WorldSnapshot>(*source);
    foreign->session = "replaced-session";
    auto stale = result;
    stale.source = foreign;

    require(!activity.capture_client_target(1, 4, stale), "A click from a replaced proxy session must never affect the current selection.");

    auto missing = input;

    auto unloaded = std::make_shared<m1tmc::WorldSnapshot>(*source);
    unloaded->chunks = {};
    missing.source = unloaded;
    auto failure = m1tmc::target_observed_world(missing);

    require(!failure.selectable && failure.first_unknown, "Unloaded terrain must remain explicitly unavailable.");
    require(activity.capture_client_target(1, 4, failure) && activity.pick_snapshot().phase == WorldPickPhase::Waiting, "An unsuccessful click must leave continuous capture armed.");

    activity.disarm_client_input(1, "Disabled by user");

    require(
        activity.pick_snapshot().phase == WorldPickPhase::Disarming &&
        activity.pick_snapshot().client_input &&
        activity.pick_snapshot().capture_pending &&
        !activity.capture_client_target(1, 5, result),
        "Pending disable must retain honest capture state while rejecting queued selection updates."
    );

    activity.cancel_pick(1, "Disabled by user");

    require(!activity.capture_client_target(1, 5, result) && !activity.pick_snapshot().client_input, "Explicit disable must reject late clicks and revoke input capture.");
}

void check_blocks(int protocol) {
    Service service;
    service.prepare(protocol);
    const auto request = service.arm(service.binding());

    service.send(block_action(protocol, "block_place", 0, {-48, 64, 80}));
    const auto first = service.wait_pick();

    require(
        first.phase == WorldPickPhase::Observed &&
        first.binding.request == request &&
        first.target->block == m1tmc::WorldBlockPosition{-48, 64, 80} &&
        first.target->kind == "interaction_attempt" &&
        first.target->source_sequence() > first.binding.after_sequence,
        "Decoded Use Item On must produce the exact bound target after the arm watermark without requiring a block change."
    );

    service.send(block_action(protocol, "block_place", 0, {-47, 64, 80}));
    service.wait_observations(2);

    require(service.pick().target->block == first.target->block && service.pick().target->sequence == first.target->sequence, "Rapid duplicate interactions must not replace a one-shot result.");

    service.cancel(request);
    service.arm(service.binding());

    service.send(block_action(protocol, "block_dig", 0, {-47, 64, 80}, 1));
    service.send(block_action(protocol, "block_dig", 0, {-47, 64, 80}, 2));
    m1tmc::PlayPacketEvent unrelated;
    unrelated.original.context = {protocol, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer};
    unrelated.original.identifier = m1tmc::test::play_packet_identifier(protocol, m1tmc::PacketDirection::ClientToServer, "use_item");
    unrelated.original.payload = {std::byte{0}, std::byte{1}};
    unrelated.original.payload.insert(unrelated.original.payload.end(), 8, std::byte{0});

    service.send(unrelated);
    service.wait_observations(4);

    require(service.pick().phase == WorldPickPhase::Waiting, "Dig cancel/finish and ordinary Use Item must not become block picks.");

    service.send(block_action(protocol, "block_dig", 0, {-46, 64, 80}, 0));
    const auto dig = service.wait_pick();

    require(
        dig.phase == WorldPickPhase::Observed &&
        dig.target->kind == "dig_start" &&
        dig.target->block == m1tmc::WorldBlockPosition{-46, 64, 80},
        "Dig start must select its decoded target rather than preceding unrelated actions."
    );
}

void check_entities(int protocol) {
    Service service;
    service.prepare(protocol);

    service.send(spawn(protocol));
    service.wait_observations(1);

    for (const int action : {0, 1, 2}) {
        const auto request = service.arm(service.binding());

        service.send(entity_action(protocol, action));
        const auto result = service.wait_pick();

        require(
            result.phase == WorldPickPhase::Observed &&
            result.target->entity == 43 &&
            result.target->lifetime &&
            result.target->dimension == service.terrain()->world_name &&
            result.target->position->x == -47.25 &&
            result.target->action_details.at("action") == (action == 0 ? "interact" : action == 1 ? "attack" : "interact_at"),
            "Entity actions must retain decoded form, exact tracked lifetime, world identity and last observed position."
        );

        if (action == 2) {
            require(result.target->action_details["hitLocation"] == nlohmann::json({0.25, 0.5, 0.75}), "Interact-at hit offsets must remain offsets rather than invented world coordinates.");
        }

        service.cancel(request);
    }

    service.arm(service.binding());

    service.send(entity_action(protocol, 0, 999));

    require(service.wait_pick().phase == WorldPickPhase::Unavailable, "An unknown entity ID must report an unresolved lifetime rather than selecting an arbitrary entity.");
}

void check_stale_and_cancelled() {
    Service service;
    service.prepare(772, false);

    service.send(block_action(772, "block_place", 0, {100, 70, 100}));
    const auto request = service.arm(service.binding());
    const auto boundary = service.session->snapshot(2).observation_sequence;

    service.send(block_action(772, "block_dig", 0, {102, 70, 100}, 0));
    auto result = service.wait_pick();

    require(
        result.phase == WorldPickPhase::Observed &&
        result.binding.after_sequence == boundary &&
        result.target->block == m1tmc::WorldBlockPosition{102, 70, 100} &&
        !service.terrain()->block(102, 70, 100),
        "Queued pre-arm attempts must not satisfy a new pick, and missing terrain must not erase known target coordinates."
    );

    service.cancel(request);
    const auto next = service.arm(service.binding());

    service.cancel(request);

    require(service.pick().phase == WorldPickPhase::Waiting && service.pick().binding.request == next, "An old cancellation token must not cancel a replacement request.");

    service.cancel(next);
    service.send(block_action(772, "block_place", 0, {103, 70, 100}));
    service.wait_observations(3);

    require(service.pick().phase == WorldPickPhase::Cancelled && !service.pick().target, "Explicitly cancelled picks must ignore later interactions.");

    auto unsupported = service.binding();
    unsupported.protocol = -1;
    unsupported.request = next + 1;
    m1tmc::WorldActivity standalone;

    require(!standalone.arm_pick(unsupported), "Unsupported pick protocols must fail explicitly.");
}

void check_boundaries_and_id_reuse() {
    Service service;
    service.prepare(772);

    service.send(spawn(772));
    service.wait_observations(1);
    service.arm(service.binding());

    service.send(entity_action(772, 1));
    const auto observed = service.wait_pick();
    const auto lifetime = observed.target->lifetime;

    service.send(spawn(772, -40));
    service.wait_observations(4);

    require(
        service.pick().phase == WorldPickPhase::Cancelled &&
        !service.pick().target &&
        service.session->entity_snapshot("id:43").entries.front().generation != lifetime,
        "Entity ID reuse before delivery must cancel a result rather than retarget a replacement lifetime."
    );

    service.arm(service.binding());

    service.send(entity_action(772, 1));
    service.wait_pick();
    const auto count = service.history()->observations;

    service.send(m1tmc::test::world::event(772, "entity_destroy", 0, {std::byte{1}, std::byte{43}}));
    service.wait_observations(count + 1);

    require(service.pick().phase == WorldPickPhase::Cancelled && !service.pick().target, "Entity removal before delivery must invalidate the captured lifetime.");

    service.arm(service.binding());
    const auto source = m1tmc::test::world::fixture(772);

    service.send(m1tmc::test::world::event(772, "login", 0, m1tmc::test::world::payload(source, "login")));

    require(service.wait_pick().phase == WorldPickPhase::Cancelled, "World boundaries must cancel a pending pick even when the dimension name is unchanged.");

    service.wait_world(service.session->snapshot(2).observation_sequence);
    service.arm(service.binding());
    service.change_dimension("minecraft:the_nether");

    require(service.pick().phase == WorldPickPhase::Cancelled, "Dimension transitions must cancel pending picks rather than relocate their binding.");

    service.arm(service.binding());

    service.stop_proxy();

    require(service.pick().phase == WorldPickPhase::Cancelled, "Proxy shutdown must cancel pending picks before draining queued observations.");
}

void check_unsupported_entity_forms() {
    Service service;
    service.prepare(772);

    service.send(spawn(772));
    service.wait_observations(1);
    service.arm(service.binding());

    service.send(entity_action(772, 3));
    service.send(entity_action(772, 0, 43, 2));
    service.send(block_action(772, "block_dig", 0, {-48, 64, 80}, 1));
    service.wait_observations(2);

    require(service.pick().phase == WorldPickPhase::Waiting, "Unsupported entity action forms and invalid hands must not become picks.");

    service.send(entity_action(772, 1));

    require(service.wait_pick().phase == WorldPickPhase::Observed, "Ignoring unsupported forms must leave a valid one-shot pick usable.");
}

void check_foreign_loss_and_malformed() {
    Service service;
    service.prepare(772);
    auto binding = service.binding();
    binding.request = 1;
    binding.after_sequence = 10;
    m1tmc::WorldActivity retained;

    require(retained.arm_pick(binding).has_value(), "A bounded pending request must arm.");

    m1tmc::WorldBlockObservation observation;
    observation.session = "another-connection";
    observation.protocol = binding.protocol;
    observation.protocol_generation = binding.protocol_generation;
    observation.dimension = binding.dimension;
    observation.dimension_sequence = binding.world_sequence;
    observation.sequence = 11;
    observation.action = m1tmc::WorldBlockAction{{0, 64, 0}, "interact", "", {}};

    retained.record(observation);

    require(retained.pick_snapshot().phase == WorldPickPhase::Waiting, "Other inspected connections must never satisfy the intended pick.");

    observation.session = binding.session;
    observation.sequence = 10;

    retained.record(observation);

    require(retained.pick_snapshot().phase == WorldPickPhase::Waiting, "An already-observed occurrence at the arm boundary must remain stale even if delivered later.");

    observation.sequence = 11;
    observation.loss_epoch = binding.loss_epoch + 1;

    retained.record(observation);

    require(retained.pick_snapshot().phase == WorldPickPhase::Cancelled, "Observation continuity loss must cancel pending selection.");

    service.arm(service.binding());
    auto malformed = entity_action(772, 0);
    malformed.session_id = service.session->snapshot(2).identity;
    malformed.protocol_generation = 5;
    malformed.sequence = service.session->snapshot(2).observation_sequence + 1;
    malformed.origin = m1tmc::PlayPacketOrigin::Received;
    malformed.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
    malformed.original.payload.pop_back();
    m1tmc::ProxySessionTestAccess::publish(*service.session, malformed);

    service.finish();

    require(service.pick().phase == WorldPickPhase::Waiting && !service.pick().target, "Malformed decoded observations must not manufacture a target.");
}

}

int main() {
    try {
        check_persistent_client_blocks();

        for (int protocol : {769, 770, 771, 772}) {
            check_blocks(protocol);
            check_entities(protocol);
        }

        check_stale_and_cancelled();
        check_boundaries_and_id_reuse();
        check_unsupported_entity_forms();
        check_foreign_loss_and_malformed();
        std::puts("PASS: framed client actions, bound one-shot picks, exact targets, lifetime boundaries and unchanged forwarding");

        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
