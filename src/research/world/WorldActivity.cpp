// SPDX-License-Identifier: MPL-2.0

#include "research/WorldActivity.hpp"

#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>

namespace m1tmc {

using std::lock_guard;
using std::make_shared;
using std::shared_ptr;
using std::string;
using std::uint64_t;

uint64_t WorldActivityEntry::source_sequence() const {
    return last_sequence ? last_sequence : sequence;
}

bool WorldActivityEntry::is_source_packet(const PlayPacketEvent& packet) const {
    return !session.empty() &&
        source_sequence() &&
        protocol_generation &&
        origin == PlayPacketOrigin::Received &&
        packet.session_id == session &&
        packet.protocol_generation == protocol_generation &&
        packet.sequence == source_sequence() &&
        packet.original.context.protocol_version == protocol &&
        packet.original.context.state == ProtocolState::Play &&
        packet.original.context.direction == direction &&
        packet.original.identifier == packet_id &&
        packet.origin == origin &&
        !packet.injected &&
        !packet.delivery &&
        !packet.interception &&
        !packet.replay_of &&
        !packet.draft_id;
}

WorldActivity::WorldActivity(WorldActivityLimits configured) : limits(configured) {
}

void WorldActivity::record(const PlayPacketEvent& event) {
    {
        lock_guard lock(mutex);

        if (
            (pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed) &&
            event.session_id == pick.binding.session &&
            (
                event.dropped_events_before ||
                event.protocol_generation != pick.binding.protocol_generation ||
                event.original.context.state != ProtocolState::Play ||
                (event.entities && event.entities->world_sequence != pick.binding.world_sequence)
            )
        ) {
            cancel_pick_locked("Pick cancelled: observation continuity, protocol or world changed");
        }
    }

    if (
        event.origin != PlayPacketOrigin::Received ||
        event.injected ||
        event.delivery ||
        event.interception ||
        event.replay_of ||
        event.draft_id ||
        event.session_id.empty() ||
        !event.protocol_generation ||
        !event.entities ||
        event.original.context.state != ProtocolState::Play
    ) {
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

        append(std::move(entry));
    }
}

void WorldActivity::record(const WorldBlockObservation& event) {
    {
        lock_guard lock(mutex);

        if (
            (pick.phase == WorldPickPhase::Waiting || pick.phase == WorldPickPhase::Observed) &&
            event.session == pick.binding.session &&
            (
                event.protocol_generation != pick.binding.protocol_generation ||
                event.dimension_sequence != pick.binding.world_sequence ||
                event.dimension != pick.binding.dimension ||
                event.loss_epoch != pick.binding.loss_epoch
            )
        ) {
            cancel_pick_locked("Pick cancelled: observed world or tracking continuity changed");
        }
    }

    if (
        event.session.empty() ||
        !event.protocol_generation ||
        (event.changes.empty() && !event.action)
    ) {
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

    if (
        !state.published ||
        state.published->revision != state.counters.revision ||
        state.published->dispatcher_drops != drops ||
        state.published->dispatcher_failures != failures ||
        state.published->evicted_sessions != evicted_sessions
    ) {
        auto result = make_shared<WorldActivitySnapshot>(state.counters);
        result->dispatcher_drops = drops;
        result->dispatcher_failures = failures;
        result->evicted_sessions = evicted_sessions;
        result->entries.assign(state.entries.begin(), state.entries.end());
        state.published = std::move(result);
    }

    return state.published;
}

void WorldActivity::append(WorldActivityEntry entry) {
    if (!limits.sessions) {
        return;
    }

    if (!states.contains(entry.session) && states.size() >= limits.sessions) {
        const auto oldest = std::min_element(states.begin(), states.end(), [](const auto& left, const auto& right) { return left.second.touched < right.second.touched; });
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

        if (
            previous.movement() &&
            previous.entity == entry.entity &&
            previous.lifetime == entry.lifetime &&
            previous.world == entry.world &&
            previous.direction == entry.direction &&
            previous.packet_id == entry.packet_id &&
            previous.world_sequence == entry.world_sequence &&
            entry.elapsed_us >= previous.last_elapsed_us &&
            entry.elapsed_us - previous.elapsed_us < 1000000
        ) {
            previous.last_sequence = entry.sequence;
            previous.last_elapsed_us = entry.elapsed_us;
            previous.last_timestamp_unix_us = entry.timestamp_unix_us;
            previous.position = std::move(entry.position);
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
        const auto oldest = std::find_if(state.entries.begin(), state.entries.end(), [movement](const auto& retained) { return retained.movement() == movement; });
        state.entries.erase(oldest);
        state.movements -= movement;
        ++state.counters.evicted;
    }

    entry.id = ++next_id;
    entry.last_sequence = entry.sequence;
    entry.last_elapsed_us = entry.elapsed_us;
    entry.last_timestamp_unix_us = entry.timestamp_unix_us;
    consider_pick(entry);
    state.entries.push_back(std::move(entry));
    state.movements += movement;
}

}
