// SPDX-License-Identifier: MPL-2.0

#include "research/WorldActivity.hpp"
#include "protocol/ProtocolVersion.hpp"

#include "protocol/play/PlayPacketName.hpp"
#include "research/WorldTarget.hpp"

#include <algorithm>

namespace m1tmc {

using std::lock_guard;
using std::make_shared;
using std::move;
using std::shared_ptr;
using std::string;
using std::uint64_t;

uint64_t WorldActivityEntry::source_sequence() const {
    return last_sequence ? last_sequence : sequence;
}

bool WorldActivityEntry::is_source_packet(const PlayPacketEvent& packet) const {
    return !session.empty() && source_sequence() && protocol_generation && origin == PlayPacketOrigin::Received && packet.session_id == session &&
        packet.protocol_generation == protocol_generation && packet.sequence == source_sequence() && packet.original.context.protocol_version == protocol &&
        packet.original.context.state == ProtocolState::Play && packet.original.context.direction == direction && packet.original.identifier == packet_id &&
        packet.origin == origin && !packet.injected && !packet.delivery && !packet.interception && !packet.replay_of && !packet.draft_id;
}

WorldActivity::WorldActivity(WorldActivityLimits configured) : limits(configured) {
}

std::expected<void, string> WorldActivity::arm_pick(WorldPickBinding binding) {
    lock_guard lock(mutex);
    if ((binding.entity && binding.region) || !binding.request || binding.request <= pick.binding.request || binding.session.empty() || !binding.protocol_generation ||
        !supports_observed_world(binding.protocol) || binding.dimension.empty() || !binding.world_sequence || !limits.sessions || !limits.discrete) {
        return std::unexpected("Picking requires a supported observed-world protocol, current dimension data and a fresh request");
    }
    pick = {move(binding), WorldPickPhase::Waiting, {}, "Waiting for a block interaction, dig start or entity interaction in Minecraft"};
    last_region_attempt.reset();
    if (pick.binding.region) {
        pick.message = "Select first corner: interact with a block, start digging or use Look target";
    }
    return {};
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

void WorldActivity::cancel_pick(uint64_t request, const string& reason) {
    lock_guard lock(mutex);
    if ((!request || request == pick.binding.request) &&
        (pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed || pick.phase == WorldPickPhase::Disarming ||
            pick.phase == WorldPickPhase::Unavailable)) {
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
    if (pick.binding.request == request && pick.binding.persistent_input &&
        (pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed)) {
        if (pick.binding.region && available && !pick.client_input) {
            pick.corners = {};
            last_region_attempt.reset();
            pick.message = "Select corner A";
        }
        if ((pick.binding.region || pick.binding.entity) && available && dropped > pick.dropped_input) {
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
    if (!request || request != binding.request || !binding.persistent_input || !pick.client_input ||
        (pick.phase != WorldPickPhase::Waiting && pick.phase != WorldPickPhase::Observed) || !result.client_camera || sequence <= pick.input_sequence ||
        !source || source->session != binding.session || source->protocol != binding.protocol || source->protocol_generation != binding.protocol_generation ||
        source->world_name != binding.dimension || source->dimension_sequence != binding.world_sequence || source->loss_epoch != binding.loss_epoch) {
        return false;
    }
    if ((binding.region || binding.entity) && pick.input_sequence && sequence != pick.input_sequence + 1) {
        pick.phase = WorldPickPhase::Unavailable;
        pick.message = "Minecraft selection stopped: click observation sequence gap; enable the mode again";
        return false;
    }
    pick.input_sequence = sequence;
    pick.phase = WorldPickPhase::Waiting;
    pick.target.reset();
    pick.message = result.message;
    if (binding.region) {
        if (!result.selectable || result.cancelled || result.intersections.empty() || !result.intersections.front().block) {
            pick.message = "Target unavailable — retry the current corner";
            return true;
        }
        if (pick.corners[0] && pick.completed_regions.size() >= limits.completed_regions) {
            pick.phase = WorldPickPhase::Unavailable;
            pick.message = "Region capture stopped: completed-region queue is full; enable Region mode again";
            return false;
        }
        const auto& hit = result.intersections.front();
        WorldPickCorner corner;
        corner.position = *hit.block;
        corner.eye_evidence = result.eye_evidence;
        corner.geometry = hit.geometry;
        corner.distance = hit.distance;
        corner.chunk_lifetime = hit.chunk_lifetime;
        corner.observation_sequence = source->observation_sequence;
        corner.state = hit.state;
        corner.client_camera = true;
        const auto index = pick.corners[0] ? 1u : 0u;
        pick.corners[index] = move(corner);
        if (index == 1) {
            pick.completed_regions.push_back({sequence, pick.corners});
            pick.corners = {};
            pick.message = "Region selected — ready for another region";
        } else {
            pick.message = "Corner A captured — select corner B";
        }
    } else {
        if (binding.entity && pick.client_inputs.size() >= limits.client_inputs) {
            pick.phase = WorldPickPhase::Unavailable;
            pick.message = "Entity selection stopped: input queue is full; enable Entity mode again";
            return false;
        }
        pick.client_target = make_shared<const WorldTargetResult>(move(result));
        if (binding.entity) {
            pick.client_inputs.push_back({sequence, pick.client_target});
        }
    }
    return true;
}

void WorldActivity::consider_pick(const WorldActivityEntry& entry) {
    if (pick.phase == WorldPickPhase::Observed && pick.target && pick.target->entity && entry.session == pick.target->session &&
        entry.entity == pick.target->entity && entry.lifetime == pick.target->lifetime &&
        (entry.kind == "remove" || entry.kind == "superseded" || entry.kind == "world_reset" || entry.kind == "tracking_gap" ||
            entry.kind == "tracking_evicted")) {
        pick.phase = WorldPickPhase::Cancelled;
        pick.target.reset();
        pick.message = "Pick cancelled: the observed entity lifetime ended or lost tracking continuity";
        return;
    }
    if (pick.binding.entity && entry.session == pick.binding.session && entry.protocol_generation == pick.binding.protocol_generation &&
        (entry.kind == "remove" || entry.kind == "superseded" || entry.kind == "tracking_gap" || entry.kind == "tracking_evicted")) {
        for (auto& input : pick.client_inputs) {
            if (!input.target || input.target->intersections.empty()) {
                continue;
            }
            const auto& target = input.target->intersections.front().entity;
            if (target && entry.entity == target->id && entry.lifetime == target->lifetime && entry.world == target->world) {
                auto unavailable = *input.target;
                unavailable.selectable = false;
                unavailable.message = "Entity target unavailable: its observed lifetime ended or lost continuity";
                const auto previous = input.target;
                input.target = make_shared<const WorldTargetResult>(move(unavailable));
                if (pick.client_target == previous) {
                    pick.client_target = input.target;
                }
            }
        }
    }
    if (pick.phase != WorldPickPhase::Waiting || entry.session != pick.binding.session) {
        return;
    }
    if (entry.protocol_generation != pick.binding.protocol_generation || entry.protocol != pick.binding.protocol ||
        entry.world_sequence != pick.binding.world_sequence || entry.dimension != pick.binding.dimension) {
        cancel_pick_locked("Pick cancelled: connection protocol or world changed");
        return;
    }
    if (pick.client_input || pick.capture_pending || pick.binding.entity) {
        return;
    }
    if (entry.sequence <= pick.binding.after_sequence || entry.direction != PacketDirection::ClientToServer ||
        (entry.kind != "interaction_attempt" && entry.kind != "dig_start" && entry.kind != "entity_interaction")) {
        return;
    }
    if (pick.binding.region) {
        if (entry.block && entry.kind != "entity_interaction") {
            WorldPickCorner corner;
            corner.position = *entry.block;
            corner.interaction = entry;
            const auto captured = capture_corner(move(corner), entry.sequence);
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
    pick.message = "Client target attempt observed; forwarding and server acceptance are unconfirmed";
}

std::expected<void, string> WorldActivity::capture_corner(WorldPickCorner corner, uint64_t after_sequence) {
    const auto index = pick.corners[0] ? 1 : 0;
    if (index == 1 && corner.interaction && pick.corners[0]->interaction && corner.position == pick.corners[0]->position) {
        const auto previous = last_region_attempt.value_or(pick.corners[0]->interaction->elapsed_us);
        const auto elapsed = corner.interaction->elapsed_us - previous;
        last_region_attempt = std::max(previous, corner.interaction->elapsed_us);
        if (elapsed < 250000) {
            pick.message =
                "Select second corner: same-block attempts less than 250 ms apart are ignored. Pause briefly or use Look target for an identical corner.";
            return std::unexpected(pick.message);
        }
    }
    if (index == 0 && corner.interaction) {
        last_region_attempt = corner.interaction->elapsed_us;
    }
    pick.corners[index] = move(corner);
    pick.binding.after_sequence = std::max(pick.binding.after_sequence, after_sequence);
    pick.phase = index == 0 ? WorldPickPhase::Waiting : WorldPickPhase::Observed;
    pick.message = index == 0 ? "Select second corner: interact with a block, start digging or use Look target"
                              : "Both block corners captured; client attempts and ray geometry do not confirm server acceptance";
    return {};
}

std::expected<void, string> WorldActivity::capture_look_corner(
    uint64_t request, const WorldTargetResult& result, std::size_t expected_corners, uint64_t after_sequence) {
    lock_guard lock(mutex);
    if (!request || request != pick.binding.request || !pick.binding.region || pick.phase != WorldPickPhase::Waiting ||
        pick.client_input || pick.capture_pending) {
        return std::unexpected("Region capture is no longer waiting on this request");
    }
    if (expected_corners != (pick.corners[0] ? 1u : 0u)) {
        pick.message = "Corner stage changed while Look target was calculating; captured corners retained. Try Look target again.";
        return std::unexpected(pick.message);
    }
    const auto& source = result.source;
    const auto& binding = pick.binding;
    if (!source || source->session != binding.session || source->protocol != binding.protocol || source->protocol_generation != binding.protocol_generation ||
        source->dimension_sequence != binding.world_sequence || source->world_name != binding.dimension || source->loss_epoch != binding.loss_epoch) {
        pick.message = "Look target belongs to a different connection or world; captured corners retained";
        return std::unexpected(pick.message);
    }
    if (!result.selectable || result.cancelled || result.intersections.empty() || !result.intersections.front().block) {
        pick.message = "No block corner captured: " + (result.selectable ? "Look target selected an entity" : result.message);
        return std::unexpected(pick.message);
    }
    const auto& hit = result.intersections.front();
    WorldPickCorner corner;
    corner.position = *hit.block;
    corner.position_evidence = result.orientation.position;
    corner.orientation_evidence = result.orientation.angles;
    corner.continuity_evidence = result.orientation.continuity;
    corner.eye_evidence = result.eye_evidence;
    corner.geometry = hit.geometry;
    corner.distance = hit.distance;
    corner.chunk_lifetime = hit.chunk_lifetime;
    corner.observation_sequence = source->observation_sequence;
    corner.state = hit.state;
    return capture_corner(move(corner), after_sequence);
}

void WorldActivity::append(WorldActivityEntry entry) {
    if (!limits.sessions) {
        return;
    }
    if (!states.contains(entry.session) && states.size() >= limits.sessions) {
        const auto oldest =
            std::min_element(states.begin(), states.end(), [](const auto& left, const auto& right) { return left.second.touched < right.second.touched; });
        states.erase(oldest);
        ++evicted_sessions;
    }
    auto& state = states[entry.session];
    if (entry.protocol_generation < state.counters.protocol_generation) {
        return;
    }
    if (state.counters.protocol_generation != entry.protocol_generation) {
        state = {};
    }
    state.counters.session = entry.session;
    state.counters.protocol_generation = entry.protocol_generation;
    state.touched = ++touched;
    ++state.counters.observations;
    ++state.counters.revision;
    const bool movement = entry.movement();
    if (movement && !state.entries.empty()) {
        auto& previous = state.entries.back();
        if (previous.movement() && previous.entity == entry.entity && previous.lifetime == entry.lifetime && previous.world == entry.world &&
            previous.direction == entry.direction && previous.packet_id == entry.packet_id && previous.world_sequence == entry.world_sequence &&
            entry.elapsed_us >= previous.last_elapsed_us && entry.elapsed_us - previous.elapsed_us < 1000000) {
            previous.last_sequence = entry.sequence;
            previous.last_elapsed_us = entry.elapsed_us;
            previous.last_timestamp_unix_us = entry.timestamp_unix_us;
            previous.position = move(entry.position);
            ++previous.observations;
            ++state.counters.coalesced;
            return;
        }
    }
    if (movement) {
        const auto window = entry.elapsed_us / 1000000;
        if (window != state.movement_window) {
            state.movement_window = window;
            state.window_entries = 0;
        }
        if (state.window_entries >= limits.movement_per_second || !limits.movement) {
            ++state.counters.omitted_movement;
            return;
        }
        ++state.window_entries;
    } else if (!limits.discrete) {
        ++state.counters.evicted;
        return;
    }
    const auto count = movement ? state.movements : state.entries.size() - state.movements;
    if (count >= (movement ? limits.movement : limits.discrete)) {
        const auto oldest =
            std::find_if(state.entries.begin(), state.entries.end(), [movement](const auto& retained) { return retained.movement() == movement; });
        state.entries.erase(oldest);
        state.movements -= movement;
        ++state.counters.evicted;
    }
    entry.id = ++next_id;
    entry.last_sequence = entry.sequence;
    entry.last_elapsed_us = entry.elapsed_us;
    entry.last_timestamp_unix_us = entry.timestamp_unix_us;
    consider_pick(entry);
    state.entries.push_back(move(entry));
    state.movements += movement;
}

void WorldActivity::record(const PlayPacketEvent& event) {
    {
        lock_guard lock(mutex);
        if ((pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed) && event.session_id == pick.binding.session &&
            (event.dropped_events_before || event.protocol_generation != pick.binding.protocol_generation ||
                event.original.context.state != ProtocolState::Play || (event.entities && event.entities->world_sequence != pick.binding.world_sequence))) {
            cancel_pick_locked("Pick cancelled: observation continuity, protocol or world changed");
        }
    }
    if (event.origin != PlayPacketOrigin::Received || event.injected || event.delivery || event.interception || event.replay_of || event.draft_id ||
        event.session_id.empty() || !event.protocol_generation || !event.entities || event.original.context.state != ProtocolState::Play) {
        return;
    }
    lock_guard lock(mutex);
    for (const auto& observation : event.entities->activity) {
        WorldActivityEntry entry;
        entry.session = event.session_id;
        entry.protocol = event.original.context.protocol_version;
        entry.protocol_generation = *event.protocol_generation;
        entry.world = observation.world;
        entry.world_sequence = observation.world_sequence;
        entry.world_source = "entity";
        entry.dimension = observation.dimension.substr(0, 512);
        entry.kind = observation.kind;
        entry.sequence = event.sequence;
        entry.elapsed_us = event.elapsed_us;
        entry.timestamp_unix_us = event.timestamp_unix_us;
        entry.direction = event.original.context.direction;
        entry.packet_id = event.original.identifier;
        entry.packet_name = string(get_play_packet_name(event.original.identifier, event.original.context).value_or(""));
        entry.entity = observation.id;
        entry.lifetime = observation.lifetime;
        entry.position = observation.position;
        entry.action_details = observation.action_details;
        if (entry.packet_name.empty() && entry.position && entry.position->sequence == event.sequence) {
            entry.packet_name = entry.position->packet_name;
        }
        append(move(entry));
    }
}

void WorldActivity::record(const WorldBlockObservation& event) {
    {
        lock_guard lock(mutex);
        if ((pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed) && event.session == pick.binding.session &&
            (event.protocol_generation != pick.binding.protocol_generation || event.dimension_sequence != pick.binding.world_sequence ||
                event.dimension != pick.binding.dimension || event.loss_epoch != pick.binding.loss_epoch)) {
            cancel_pick_locked("Pick cancelled: observed world or tracking continuity changed");
        }
    }
    if (event.session.empty() || !event.protocol_generation || (event.changes.empty() && !event.action)) {
        return;
    }
    lock_guard lock(mutex);
    WorldActivityEntry entry;
    entry.session = event.session;
    entry.protocol = event.protocol;
    entry.protocol_generation = event.protocol_generation;
    entry.world = event.world;
    entry.world_sequence = event.dimension_sequence;
    entry.world_source = "terrain";
    entry.dimension = event.dimension.substr(0, 512);
    entry.sequence = event.sequence;
    entry.elapsed_us = event.elapsed_us;
    entry.timestamp_unix_us = event.timestamp_unix_us;
    entry.packet_id = event.packet_id;
    entry.packet_name = event.packet_name;
    entry.loss_epoch = event.loss_epoch;
    if (event.action) {
        entry.kind = event.action->kind == "dig" ? "dig_" + event.action->phase : "interaction_attempt";
        entry.direction = PacketDirection::ClientToServer;
        entry.block = event.action->position;
        entry.action_details = event.action->details;
        append(entry);
    }
    for (const auto& change : event.changes) {
        entry.kind = "block_change";
        entry.direction = PacketDirection::ServerToClient;
        entry.block = change.position;
        entry.previous_state = change.previous;
        entry.current_state = change.current;
        entry.loaded_sequence = change.loaded_sequence;
        append(entry);
    }
}

shared_ptr<const WorldActivitySnapshot> WorldActivity::snapshot(const string& session, uint64_t generation, uint64_t drops, uint64_t failures) const {
    lock_guard lock(mutex);
    const auto found = states.find(session);
    if (found == states.end() || found->second.counters.protocol_generation != generation) {
        return {};
    }
    const auto& state = found->second;
    if (!state.published || state.published->revision != state.counters.revision || state.published->dispatcher_drops != drops ||
        state.published->dispatcher_failures != failures || state.published->evicted_sessions != evicted_sessions) {
        auto result = make_shared<WorldActivitySnapshot>(state.counters);
        result->dispatcher_drops = drops;
        result->dispatcher_failures = failures;
        result->evicted_sessions = evicted_sessions;
        result->entries.assign(state.entries.begin(), state.entries.end());
        state.published = move(result);
    }
    return state.published;
}

}
