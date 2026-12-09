// SPDX-License-Identifier: MPL-2.0

#include "research/WorldActivity.hpp"
#include "protocol/ProtocolVersion.hpp"

#include "research/WorldTarget.hpp"

#include <algorithm>

namespace m1tmc {

using std::lock_guard;
using std::make_shared;
using std::string;
using std::uint64_t;

namespace {

bool matches_pick_source(const WorldSnapshot& source, const WorldPickBinding& binding) {
    return source.session == binding.session &&
        source.protocol == binding.protocol &&
        source.protocol_generation == binding.protocol_generation &&
        source.world_name == binding.dimension &&
        source.dimension_sequence == binding.world_sequence &&
        source.loss_epoch == binding.loss_epoch;
}

WorldPickCorner target_corner(const WorldTargetResult& result) {
    const auto& hit = result.intersections.front();
    WorldPickCorner corner;
    corner.position = *hit.block;
    corner.eye_evidence = result.eye_evidence;
    corner.geometry = hit.geometry;
    corner.distance = hit.distance;
    corner.chunk_lifetime = hit.chunk_lifetime;
    corner.observation_sequence = result.source->observation_sequence;
    corner.state = hit.state;

    return corner;
}

}

std::expected<void, string> WorldActivity::arm_pick(WorldPickBinding binding) {
    lock_guard lock(mutex);

    if (
        (binding.entity && binding.region) ||
        (binding.block_or_entity && (!binding.persistent_input || binding.region || binding.entity)) ||
        !binding.request ||
        binding.request <= pick.binding.request ||
        binding.session.empty() ||
        !binding.protocol_generation ||
        !supports_observed_world(binding.protocol) ||
        binding.dimension.empty() ||
        !binding.world_sequence ||
        !limits.sessions ||
        !limits.discrete
    ) {
        return std::unexpected("Picking requires a supported observed-world protocol, current dimension data and a fresh request");
    }

    pick = {
        std::move(binding),
        WorldPickPhase::Waiting,
        {},
        "Waiting for a block interaction, dig start or entity interaction in Minecraft"
    };
    last_region_attempt.reset();

    if (pick.binding.region) {
        pick.message = "Select first corner: interact with a block, start digging or use Look target";
    } else if (pick.binding.block_or_entity) {
        pick.message = "Select a block or entity in Minecraft";
    }

    return {};
}

void WorldActivity::cancel_pick(uint64_t request, const string& reason) {
    lock_guard lock(mutex);

    if ((!request || request == pick.binding.request) && (
        pick.phase == WorldPickPhase::Waiting ||
        pick.phase == WorldPickPhase::Observed ||
        pick.phase == WorldPickPhase::Disarming ||
        pick.phase == WorldPickPhase::Unavailable
    )) {
        cancel_pick_locked(reason);
    }
}

WorldPickSnapshot WorldActivity::pick_snapshot() const {
    lock_guard lock(mutex);

    return pick;
}

void WorldActivity::set_input_status(uint64_t request, WorldInputStatus status) {
    lock_guard lock(mutex);

    if (pick.binding.request == request) {
        pick.input_status = std::move(status);
    }
}

void WorldActivity::set_client_input(uint64_t request, bool available, bool pending, uint64_t dropped) {
    lock_guard lock(mutex);

    if (
        pick.binding.request == request &&
        pick.binding.persistent_input &&
        (pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed)
    ) {
        if (pick.binding.region && available && !pick.client_input) {
            pick.corners = {};
            last_region_attempt.reset();
            pick.message = "Select corner A";
        }

        if (
            (pick.binding.region || pick.binding.queues_targets()) &&
            available &&
            dropped > pick.dropped_input
        ) {
            pick.phase = WorldPickPhase::Unavailable;
            pick.message = "Minecraft selection stopped: click observations were lost; enable the mode again";
        }

        pick.client_input = available;
        pick.capture_pending = pending;
        pick.dropped_input = dropped;
    }
}

void WorldActivity::disarm_client_input(uint64_t request, const string& reason) {
    lock_guard lock(mutex);

    if (request == pick.binding.request && pick.binding.persistent_input) {
        pick.phase = WorldPickPhase::Disarming;
        pick.capture_pending = true;
        pick.message = reason;
    }
}

void WorldActivity::acknowledge_selections(uint64_t request, uint64_t through_sequence) {
    lock_guard lock(mutex);

    if (request != pick.binding.request) {
        return;
    }

    while (!pick.client_inputs.empty() && pick.client_inputs.front().sequence <= through_sequence) {
        pick.client_inputs.pop_front();
    }

    while (!pick.completed_regions.empty() && pick.completed_regions.front().input_sequence <= through_sequence) {
        pick.completed_regions.pop_front();
    }
}

bool WorldActivity::capture_client_target(uint64_t request, uint64_t sequence, WorldTargetResult result) {
    lock_guard lock(mutex);
    const auto& source = result.source;
    const auto& binding = pick.binding;

    if (
        !request ||
        request != binding.request ||
        !binding.persistent_input ||
        !pick.client_input ||
        (pick.phase != WorldPickPhase::Waiting && pick.phase != WorldPickPhase::Observed) ||
        !result.client_camera ||
        sequence <= pick.input_sequence ||
        !source ||
        !matches_pick_source(*source, binding)
    ) {
        return false;
    }

    if (
        (binding.region || binding.queues_targets()) &&
        pick.input_sequence &&
        sequence != pick.input_sequence + 1
    ) {
        pick.phase = WorldPickPhase::Unavailable;
        pick.message = "Minecraft selection stopped: click observation sequence gap; enable the mode again";

        return false;
    }

    pick.input_sequence = sequence;
    pick.phase = WorldPickPhase::Waiting;
    pick.target.reset();
    pick.message = result.message;

    if (binding.region) {
        if (
            !result.selectable ||
            result.cancelled ||
            result.intersections.empty() ||
            !result.intersections.front().block
        ) {
            pick.message = "Target unavailable. Select the current corner again.";

            return true;
        }

        if (pick.corners[0] && pick.completed_regions.size() >= limits.completed_regions) {
            pick.phase = WorldPickPhase::Unavailable;
            pick.message = "Region capture stopped: completed-region queue is full; enable Region mode again";

            return false;
        }

        auto corner = target_corner(result);
        corner.client_camera = true;

        const auto index = pick.corners[0] ? 1u : 0u;
        pick.corners[index] = std::move(corner);

        if (index == 1) {
            pick.completed_regions.push_back({sequence, pick.corners});
            pick.corners = {};
            pick.message = "Region selected. Select another region.";
        } else {
            pick.message = "Corner A selected. Select corner B.";
        }
    } else {
        if (binding.queues_targets() && pick.client_inputs.size() >= limits.client_inputs) {
            pick.phase = WorldPickPhase::Unavailable;
            pick.message = "Minecraft selection stopped: input queue is full, enable selection again";

            return false;
        }

        if (binding.block_or_entity && result.selectable && !result.client_confirmed) {
            result.selectable = false;
            result.intersections.clear();
            result.message = "Minecraft did not report a crosshair target";
            pick.message = result.message;
        }

        pick.client_target = make_shared<const WorldTargetResult>(std::move(result));

        if (binding.queues_targets()) {
            pick.client_inputs.push_back({sequence, pick.client_target});
        }
    }

    return true;
}

std::expected<void, string> WorldActivity::capture_look_corner(uint64_t request, const WorldTargetResult& result, std::size_t expected_corners, uint64_t after_sequence) {
    lock_guard lock(mutex);

    if (
        !request ||
        request != pick.binding.request ||
        !pick.binding.region ||
        pick.phase != WorldPickPhase::Waiting ||
        pick.client_input ||
        pick.capture_pending
    ) {
        return std::unexpected("Region capture is no longer waiting on this request");
    }

    if (expected_corners != (pick.corners[0] ? 1u : 0u)) {
        pick.message = "Corner stage changed while Look target was calculating, captured corners retained. Try Look target again.";

        return std::unexpected(pick.message);
    }

    const auto& source = result.source;
    const auto& binding = pick.binding;

    if (
        !source ||
        !matches_pick_source(*source, binding)
    ) {
        pick.message = "Look target belongs to a different connection or world, captured corners retained";

        return std::unexpected(pick.message);
    }

    if (
        !result.selectable ||
        result.cancelled ||
        result.intersections.empty() ||
        !result.intersections.front().block
    ) {
        pick.message = "No block corner captured: " + (result.selectable ? "Look target selected an entity" : result.message);

        return std::unexpected(pick.message);
    }

    auto corner = target_corner(result);
    corner.position_evidence = result.orientation.position;
    corner.orientation_evidence = result.orientation.angles;
    corner.continuity_evidence = result.orientation.continuity;

    return capture_corner(std::move(corner), after_sequence);
}

void WorldActivity::cancel_pick_locked(const string& reason) {
    pick.phase = WorldPickPhase::Cancelled;
    pick.target.reset();
    pick.corners = {};
    pick.completed_regions.clear();
    pick.client_inputs.clear();
    pick.client_input = false;
    pick.capture_pending = false;
    pick.client_target.reset();
    last_region_attempt.reset();
    pick.message = reason;
}

void WorldActivity::consider_pick(const WorldActivityEntry& entry) {
    if (
        pick.phase == WorldPickPhase::Observed &&
        pick.target &&
        pick.target->entity &&
        entry.session == pick.target->session &&
        entry.entity == pick.target->entity &&
        entry.lifetime == pick.target->lifetime &&
        (entry.kind == "remove" || entry.kind == "superseded" || entry.kind == "world_reset" || entry.kind == "tracking_gap" || entry.kind == "tracking_evicted")
    ) {
        pick.phase = WorldPickPhase::Cancelled;
        pick.target.reset();
        pick.message = "Pick cancelled: the observed entity lifetime ended or lost tracking continuity";

        return;
    }

    if (
        pick.binding.queues_targets() &&
        entry.session == pick.binding.session &&
        entry.protocol_generation == pick.binding.protocol_generation &&
        (entry.kind == "remove" || entry.kind == "superseded" || entry.kind == "tracking_gap" || entry.kind == "tracking_evicted")
    ) {
        for (auto& input : pick.client_inputs) {
            if (!input.target || input.target->intersections.empty()) {
                continue;
            }

            const auto& target = input.target->intersections.front().entity;

            if (
                target &&
                entry.entity == target->id &&
                entry.lifetime == target->lifetime &&
                entry.world == target->world
            ) {
                auto unavailable = *input.target;
                unavailable.selectable = false;
                unavailable.message = "Entity target unavailable: its observed lifetime ended or lost continuity";
                const auto previous = input.target;
                input.target = make_shared<const WorldTargetResult>(std::move(unavailable));

                if (pick.client_target == previous) {
                    pick.client_target = input.target;
                }
            }
        }
    }

    if (pick.phase != WorldPickPhase::Waiting || entry.session != pick.binding.session) {
        return;
    }

    if (
        entry.protocol_generation != pick.binding.protocol_generation ||
        entry.protocol != pick.binding.protocol ||
        entry.world_sequence != pick.binding.world_sequence ||
        entry.dimension != pick.binding.dimension
    ) {
        cancel_pick_locked("Pick cancelled: connection protocol or world changed");

        return;
    }

    if (pick.client_input || pick.capture_pending || pick.binding.queues_targets()) {
        return;
    }

    if (
        entry.sequence <= pick.binding.after_sequence ||
        entry.direction != PacketDirection::ClientToServer ||
        (entry.kind != "interaction_attempt" && entry.kind != "dig_start" && entry.kind != "entity_interaction")
    ) {
        return;
    }

    if (pick.binding.region) {
        if (entry.block && entry.kind != "entity_interaction") {
            WorldPickCorner corner;
            corner.position = *entry.block;
            corner.interaction = entry;
            const auto captured = capture_corner(std::move(corner), entry.sequence);

            if (!captured) {
                pick.message = captured.error();
            }
        }

        return;
    }

    pick.target = entry;

    if (entry.kind == "entity_interaction" && !entry.lifetime) {
        pick.phase = WorldPickPhase::Unavailable;
        pick.message = "Entity target has no reliably observed spawned lifetime in this world. No entity was selected.";

        return;
    }

    pick.phase = WorldPickPhase::Observed;
    pick.message = "Client target attempt observed, forwarding and server acceptance are unconfirmed";
}

std::expected<void, string> WorldActivity::capture_corner(WorldPickCorner corner, uint64_t after_sequence) {
    const auto index = pick.corners[0] ? 1 : 0;

    if (
        index == 1 &&
        corner.interaction &&
        pick.corners[0]->interaction &&
        corner.position == pick.corners[0]->position
    ) {
        const auto previous = last_region_attempt.value_or(pick.corners[0]->interaction->elapsed_us);
        const auto elapsed = corner.interaction->elapsed_us - previous;
        last_region_attempt = std::max(previous, corner.interaction->elapsed_us);

        if (elapsed < 250000) {
            pick.message = "Select second corner: same-block attempts less than 250 ms apart are ignored. Pause briefly or use Look target for an identical corner.";

            return std::unexpected(pick.message);
        }
    }

    if (index == 0 && corner.interaction) {
        last_region_attempt = corner.interaction->elapsed_us;
    }

    pick.corners[index] = std::move(corner);
    pick.binding.after_sequence = std::max(pick.binding.after_sequence, after_sequence);
    pick.phase = index == 0 ? WorldPickPhase::Waiting : WorldPickPhase::Observed;
    pick.message = index == 0 ? "Select second corner: interact with a block, start digging or use Look target" : "Both block corners captured; client attempts and ray geometry do not confirm server acceptance";

    return {};
}

}
