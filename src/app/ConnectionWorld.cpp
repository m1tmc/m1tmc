// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"

#include "research/WorldTarget.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::expected;
using std::make_unique;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr uint64_t MAXIMUM_AGENT_CLICK_AGE_MS = 250;

}

void ConnectionService::set_block_observer(BlockObserver observer) {
    block_observer = std::move(observer);
    configure_block_observer();
}

void ConnectionService::configure_block_observer() {
    if (!observations) {
        return;
    }

    if (!block_observer && !program_runner) {
        observations->set_block_observer({});
        return;
    }

    observations->set_block_observer([this](const WorldBlockObservation& observed) {
        for (const auto& session : session_snapshots()) {
            if (session.identity == observed.session) {
                if (program_runner) {
                    program_runner->observe_blocks(session.number, observed);
                }

                if (block_observer) {
                    block_observer(session.number, observed);
                }

                break;
            }
        }
    });
}

size_t ConnectionService::pending_world_chunks() const {
    return observations ? observations->pending_chunks() : 0;
}

shared_ptr<const WorldSnapshot> ConnectionService::world_snapshot(uint64_t number) const {
    if (!observations) {
        return {};
    }

    for (const auto& session : session_snapshots()) {
        if (session.number == number && session.state == ProtocolState::Play && session.inspecting) {
            const auto observed = observations->world_snapshot(session.identity);

            if (observed &&
                observed->protocol_generation == session.protocol_generation &&
                session.protocol &&
                observed->protocol == *session.protocol) {
                return observed;
            }

            return {};
        }
    }

    return {};
}

shared_ptr<const WorldActivitySnapshot> ConnectionService::world_activity_snapshot(const string& identity, uint64_t generation) const {
    return observations ? observations->activity_snapshot(identity, generation) : nullptr;
}

void ConnectionService::enable_entity_reference_preparation(EntityReferencePreparation::Generate generate) {
    if (!entity_references) {
        entity_references = make_unique<EntityReferencePreparation>(context, std::move(generate));
    }
}

std::string ConnectionService::entity_reference_release(uint64_t number) const {
    const auto source = world_snapshot(number);

    return source ? entity_reference_release(*source) : std::string{};
}

std::string ConnectionService::entity_reference_release(const WorldSnapshot& source) const {
    const auto* definition = get_protocol_definition(source.protocol);

    if (!definition) {
        return {};
    }

    const auto supports = [&](std::string_view release) {
        return std::ranges::find(definition->minecraft_releases, release) != definition->minecraft_releases.end();
    };

    if (!source.release.empty()) {
        return supports(source.release) ? source.release : std::string{};
    }

    const auto agent_release = input_status.find(source.session);

    if (agent_release != input_status.end() &&
        agent_release->second.release_generation == source.protocol_generation &&
        (agent_release->second.report.flags & AgentInputConfigured) &&
        supports(agent_release->second.report.release)) {
        return agent_release->second.report.release;
    }

    if (definition->minecraft_releases.size() == 1) {
        return std::string(definition->minecraft_releases.front());
    }

    return {};
}

std::string ConnectionService::entity_reference_status(uint64_t number) const {
    const auto source = world_snapshot(number);
    return entity_references && source ? entity_references->status(source->protocol, entity_reference_release(number)) : std::string{};
}

void ConnectionService::prepare_entity_references(const WorldBlockObservation& observed) {
    for (const auto& session : session_snapshots()) {
        if (session.identity == observed.session && session.protocol_generation == observed.protocol_generation && session.can_observe_entities()) {
            entity_references->request(observed.protocol, entity_reference_release(session.number));
            break;
        }
    }
}

EntityTargetSnapshot ConnectionService::targeting_snapshot(uint64_t number) const {
    return proxy ? proxy->targeting_snapshot(number, entity_reference_release(number)) : EntityTargetSnapshot{};
}

EntitySnapshot ConnectionService::entity_snapshot(uint64_t number, std::string_view filter, bool include_removed, std::size_t maximum_entries) const {
    return proxy ? proxy->entity_snapshot(number, filter, include_removed, maximum_entries) : EntitySnapshot{};
}

EntityViewpoint ConnectionService::viewpoint_snapshot(uint64_t number, std::int32_t id, uint64_t lifetime) const {
    if (!proxy) {
        EntityViewpoint unavailable;
        unavailable.sample.issue = "The POV proxy is stopped";
        return unavailable;
    }

    const auto terrain = world_snapshot(number);
    const auto release = terrain ? entity_reference_release(*terrain) : std::string{};
    auto result = proxy->viewpoint_snapshot(number, id, lifetime, release);

    if (!result.sample.available) {
        return result;
    }

    if (!terrain ||
        terrain->session != result.session ||
        !terrain->dimension.available ||
        terrain->protocol != result.protocol ||
        terrain->protocol_generation != result.protocol_generation ||
        terrain->dimension_sequence != result.world_sequence ||
        terrain->world_name != result.dimension) {
        result.sample.available = false;
        result.sample.issue = "POV requires matching live world/dimension evidence";
    } else {
        result.loss_epoch = terrain->loss_epoch;
    }

    return result;
}

EntityHistorySnapshot ConnectionService::entity_history_snapshot(uint64_t number, std::int32_t id, uint64_t generation) const {
    return proxy ? proxy->entity_history_snapshot(number, id, generation) : EntityHistorySnapshot{};
}

optional<EntityAliasServer> ConnectionService::entity_alias_server(uint64_t number) const {
    return proxy ? proxy->entity_alias_server(number) : std::nullopt;
}

expected<void, string> ConnectionService::arm_world_pick(uint64_t number, WorldPickBinding binding) {
    if (!observations || !observations->running()) {
        return unexpected("Start an inspectable Minecraft connection before picking");
    }

    if (binding.persistent_input && world_input_status(number).readiness == WorldInputReadiness::HookUnavailable) {
        return unexpected("Required Minecraft input hook unavailable; see connection diagnostics");
    }

    if (world_pick_snapshot().phase == WorldPickPhase::Disarming) {
        return unexpected("Wait for Minecraft input capture to stop before starting another selection");
    }

    const auto world = world_snapshot(number);

    for (const auto& session : session_snapshots()) {
        if (session.number != number) {
            continue;
        }

        if (!session.can_observe_entities() ||
            session.identity != binding.session ||
            session.protocol != binding.protocol ||
            session.protocol_generation != binding.protocol_generation ||
            !world ||
            !world->dimension.available ||
            session.world_sequence != binding.world_sequence ||
            world->dimension_sequence != binding.world_sequence ||
            world->world_name != binding.dimension ||
            world->loss_epoch != binding.loss_epoch) {
            return unexpected("The selected connection, protocol or observed world changed before picking could start");
        }

        binding.after_sequence = session.observation_sequence;
        const auto drops = observations->dropped_events();
        const auto armed = observations->activity().arm_pick(std::move(binding));

        if (armed) {
            pick_session = number;
            pick_dispatcher_drops = drops;
            ++input_control.revision;

            const auto current = observations->activity().pick_snapshot();
            input_control.request = current.binding.persistent_input ? current.binding.request : 0;
            retained_pick = {};
        }

        return armed;
    }

    return unexpected("The selected Minecraft connection is no longer available");
}

expected<void, string> ConnectionService::capture_world_corner(uint64_t number, uint64_t request, const WorldTargetResult& result, std::size_t expected_corners) {
    if (!observations) {
        return unexpected("Region capture is unavailable");
    }

    const auto pending = world_pick_snapshot();

    if (pending.binding.request != request || !pending.binding.region || pending.phase != WorldPickPhase::Waiting) {
        return unexpected("Region capture is no longer waiting on this request");
    }

    auto checked = result;
    const auto issue = world_target_unavailable(result, {world_snapshot(number), targeting_snapshot(number)});

    if (!issue.empty()) {
        checked.selectable = false;
        checked.message = issue;
    }

    for (const auto& session : session_snapshots()) {
        if (session.number == number && session.can_observe_entities()) {
            return observations->activity().capture_look_corner(request, checked, expected_corners, session.observation_sequence);
        }
    }

    return unexpected("The intended live connection is no longer available");
}

void ConnectionService::acknowledge_world_selections(uint64_t request, uint64_t through_sequence) {
    if (observations) {
        observations->activity().acknowledge_selections(request, through_sequence);
    }
}

void ConnectionService::cancel_world_pick(uint64_t request, const string& reason) {
    if (!observations) {
        return;
    }

    auto& activity = observations->activity();
    const auto current = activity.pick_snapshot();

    if (request && request != current.binding.request) {
        return;
    }

    const bool inactive = current.phase == WorldPickPhase::Idle ||
        current.phase == WorldPickPhase::Cancelled ||
        current.phase == WorldPickPhase::Unavailable;

    if (current.phase == WorldPickPhase::Disarming || (inactive && !input_control.request)) {
        return;
    }

    if (input_control.request && input_control.request == current.binding.request) {
        ++input_control.revision;
        input_control.request = 0;
    }

    if (current.binding.persistent_input && std::chrono::steady_clock::now() < input_lease_until) {
        activity.disarm_client_input(current.binding.request, reason);
        return;
    }

    activity.cancel_pick(request, reason);
}

WorldPickSnapshot ConnectionService::world_pick_snapshot() {
    const auto now = std::chrono::steady_clock::now();

    if (retained_pick.phase == WorldPickPhase::Disarming) {
        if (now < input_lease_until) {
            return retained_pick;
        }

        retained_pick.phase = WorldPickPhase::Cancelled;
        retained_pick.client_input = false;
        retained_pick.capture_pending = false;
        input_lease_until = {};
    }

    if (!observations) {
        return retained_pick;
    }

    auto& activity = observations->activity();
    auto current = activity.pick_snapshot();
    current.input_status = world_input_status(pick_session);
    activity.set_input_status(current.binding.request, current.input_status);

    if (!current.binding.request && retained_pick.binding.request) {
        return retained_pick;
    }

    advance_world_pick(activity, current, now);

    return activity.pick_snapshot();
}

void ConnectionService::advance_world_pick(WorldActivity& activity, const WorldPickSnapshot& current, std::chrono::steady_clock::time_point now) {
    if (current.phase == WorldPickPhase::Disarming) {
        if (now >= input_lease_until) {
            finish_world_pick_disarm(activity, current);
        }

        return;
    }

    const auto& binding = current.binding;

    if (current.phase != WorldPickPhase::Waiting && current.phase != WorldPickPhase::Observed) {
        if (input_control.request && binding.request == input_control.request) {
            cancel_world_pick(binding.request, current.message);
        }

        return;
    }

    if (binding.persistent_input && current.input_status.readiness == WorldInputReadiness::HookUnavailable) {
        cancel_world_pick(binding.request, "Required Minecraft input hook unavailable; see connection diagnostics");
        return;
    }

    const auto world = world_snapshot(pick_session);

    if ((current.client_input || current.capture_pending) && now >= input_lease_until) {
        activity.set_client_input(binding.request, false, false, current.dropped_input);
    }

    const auto sessions = session_snapshots();
    const auto session = std::find_if(sessions.begin(), sessions.end(), [this](const auto& value) { return value.number == pick_session; });

    if (session == sessions.end() ||
        !session->can_observe_entities() ||
        session->identity != binding.session ||
        session->world_sequence != binding.world_sequence ||
        !world ||
        !world->dimension.available ||
        world->session != binding.session ||
        world->protocol_generation != binding.protocol_generation ||
        world->dimension_sequence != binding.world_sequence ||
        world->world_name != binding.dimension ||
        world->loss_epoch != binding.loss_epoch ||
        !observations->running() ||
        observations->dropped_events() != pick_dispatcher_drops) {
        cancel_world_pick(binding.request, "Pick cancelled: connection, world or observation continuity changed");
        return;
    }

    if (!current.target || !current.target->entity) {
        return;
    }

    const auto entity = entity_snapshot(pick_session, "id:" + to_string(*current.target->entity), false, 1);

    if (entity.entries.empty() ||
        entity.entries.front().state != EntityState::Spawned ||
        entity.entries.front().generation != current.target->lifetime ||
        entity.entries.front().world != current.target->world) {
        cancel_world_pick(binding.request, "Pick cancelled: the target entity was removed, replaced or lost from tracking");
    }
}

void ConnectionService::finish_world_pick_disarm(WorldActivity& activity, const WorldPickSnapshot& current) {
    activity.cancel_pick(current.binding.request, current.message);
    input_lease_until = {};
}

WorldInputStatus ConnectionService::world_input_status(uint64_t number) const {
    const auto sessions = session_snapshots();
    const auto session = std::ranges::find_if(sessions, [number](const auto& item) { return item.number == number; });

    if (session == sessions.end()) {
        return {};
    }

    const auto found = input_status.find(session->identity);

    if (found == input_status.end()) {
        return {};
    }

    const auto& state = found->second;
    const auto& report = state.report;
    const auto now = std::chrono::steady_clock::now();
    auto detail = "Agent input: release " + (report.release.empty() ? "unknown" : report.release) + " | capabilities " + to_string(report.flags) +
        " | failure " + to_string(report.failure) + " | status sequence " + to_string(report.sequence);

    if (report.failure == 1) {
        detail += "\nMinecraft input mappings unavailable. Check the client release and the agent setup log.";
    } else if (report.failure == 2) {
        detail += "\nMinecraft input hook installation failed. Restart Minecraft and check the agent setup log.";
    } else if (report.failure == 3) {
        detail += "\nThe agent could not access mapped Minecraft input. Check the client release and the agent setup log.";
    }

    if (report.failure) {
        return {WorldInputReadiness::HookUnavailable, detail};
    }

    if (report.flags & AgentInputConfigured) {
        detail += "\nMinecraft input mappings loaded.";
    } else if (report.sequence) {
        detail += "\nWaiting for Minecraft input mappings.";
    }

    if (now - state.contact >= AGENT_INPUT_LEASE) {
        return {WorldInputReadiness::CommunicationUnavailable, detail};
    }

    const bool confirmed = now - state.confirmed < AGENT_INPUT_LEASE &&
        state.protocol_generation == session->protocol_generation &&
        state.world_sequence == session->world_sequence;
    constexpr auto hooks = AgentInputConfigured | AgentInputMouseHook | AgentInputDisconnectHook | AgentInputTargetHook | AgentInputAccess;
    constexpr auto required_context = AgentInputContext | AgentInputTargetFrame;

    if (report.sequence && (report.flags & hooks) != hooks) {
        return {WorldInputReadiness::Preparing, detail};
    }

    if (!confirmed || (report.sequence && (report.flags & required_context) != required_context)) {
        return {WorldInputReadiness::ContextUnavailable, detail};
    }

    return {WorldInputReadiness::Ready, detail};
}

bool ConnectionService::handle_agent_input_status(const AgentInputStatus& report) {
    if (!keys) {
        return false;
    }

    const auto owner = keys->selection_session(report.fingerprint, report.token);
    const auto sessions = session_snapshots();
    const auto found = std::find_if(sessions.begin(), sessions.end(), [&](const auto& session) {
        return owner && session.identity == *owner;
    });

    if (found == sessions.end()) {
        return false;
    }

    if (!report.release.empty() && found->protocol) {
        const auto* definition = get_protocol_definition(*found->protocol);

        if (!definition || std::ranges::find(definition->minecraft_releases, report.release) == definition->minecraft_releases.end()) {
            return false;
        }
    }

    std::erase_if(input_status, [&](const auto& item) {
        return std::ranges::none_of(sessions, [&](const auto& session) { return session.identity == item.first; });
    });

    auto& state = input_status[*owner];

    if (report.sequence <= state.report.sequence) {
        return false;
    }

    const bool new_release = state.release_generation != found->protocol_generation ||
        state.report.release != report.release ||
        !(state.report.flags & AgentInputConfigured);

    state.report = report;
    state.release_generation = found->protocol_generation;
    state.report.token = {};
    state.report.fingerprint = {};
    state.contact = std::chrono::steady_clock::now();

    if (entity_references && new_release && found->protocol && (report.flags & AgentInputConfigured)) {
        entity_references->request(*found->protocol, entity_reference_release(found->number));
    }

    return true;
}

AgentInputControl ConnectionService::handle_agent_input(const AgentInput& input) {
    if (!keys || !observations) {
        return {};
    }

    const auto owner = keys->selection_session(input.fingerprint, input.token);

    if (!owner) {
        return {};
    }

    const auto sessions = session_snapshots();
    const auto owner_session = std::ranges::find_if(sessions, [&](const auto& session) { return session.identity == *owner; });

    if (owner_session == sessions.end()) {
        return {};
    }

    std::erase_if(input_status, [&](const auto& item) {
        return std::ranges::none_of(sessions, [&](const auto& session) { return session.identity == item.first; });
    });

    record_agent_input_presence(input, *owner_session);

    const auto pending = world_pick_snapshot();
    const auto& binding = pending.binding;

    if (binding.session != *owner) {
        return {input_control.revision, 0};
    }

    if (pending.phase == WorldPickPhase::Disarming) {
        if (input.control_revision == input_control.revision && input.active_request == 0) {
            finish_world_pick_disarm(observations->activity(), pending);
        }

        return {input_control.revision, 0};
    }

    if (!binding.persistent_input || pending.phase != WorldPickPhase::Waiting || input_control.request != binding.request) {
        return {input_control.revision, 0};
    }

    const auto source = world_snapshot(pick_session);
    const auto* protocol = source ? get_protocol_definition(source->protocol) : nullptr;

    if (!source ||
        source->session != *owner ||
        !protocol ||
        std::ranges::find(protocol->minecraft_releases, input.release) == protocol->minecraft_releases.end()) {
        return {input_control.revision, 0};
    }

    const auto observed = input.target ? targeting_snapshot(pick_session) : EntityTargetSnapshot{};
    advance_agent_pick(input, pending, source);

    auto reply = input_control;

    if (!input.target ||
        !observed.player ||
        !observed.player->reliable_lifetime ||
        observed.session != source->session ||
        observed.world_sequence != source->dimension_sequence ||
        observed.player->id != input.target->player_id ||
        !client_target_dimension_matches(*input.target, *source)) {
        return reply;
    }

    reply.world_sequence = source->dimension_sequence;

    if (input.target->kind != ClientTargetKind::Entity) {
        return reply;
    }

    const auto entity = std::ranges::find_if(observed.entities, [&](const auto& candidate) {
        return candidate.id == input.target->entity_id && candidate.world == observed.world;
    });

    if (entity != observed.entities.end() &&
        entity->reliable_lifetime &&
        (input.target->entity_lifetime == 0 || input.target->entity_lifetime == entity->lifetime)) {
        reply.entity_lifetime = entity->lifetime;
    }

    return reply;
}

void ConnectionService::record_agent_input_presence(const AgentInput& input, const SessionSnapshot& owner) {
    auto& presence = input_status[owner.identity];
    presence.contact = std::chrono::steady_clock::now();

    if (!input.target) {
        return;
    }

    const auto world = world_snapshot(owner.number);
    const auto view = entity_snapshot(owner.number, "id:" + to_string(input.target->player_id), false, 0);

    if (!world ||
        !view.local_player ||
        view.local_player->state != EntityState::Spawned ||
        view.local_player->observation_gaps.contains("lifetime") ||
        view.session != world->session ||
        view.world_sequence != world->dimension_sequence ||
        view.local_player->id != input.target->player_id ||
        !client_target_dimension_matches(*input.target, *world) ||
        owner.protocol_generation != world->protocol_generation) {
        return;
    }

    const auto* protocol = get_protocol_definition(world->protocol);

    if (protocol && std::ranges::find(protocol->minecraft_releases, input.release) != protocol->minecraft_releases.end()) {
        presence.confirmed = presence.contact;
        presence.world_sequence = world->dimension_sequence;
        presence.protocol_generation = world->protocol_generation;
    }
}

void ConnectionService::advance_agent_pick(const AgentInput& input, const WorldPickSnapshot& pending, const shared_ptr<const WorldSnapshot>& source) {
    const auto& binding = pending.binding;
    const bool queued_selection = binding.region || binding.queues_targets();
    const bool acknowledged = input.control_revision == input_control.revision && input.active_request == binding.request;

    if (queued_selection && pending.client_input && !acknowledged) {
        return;
    }

    input_lease_until = std::chrono::steady_clock::now() + AGENT_INPUT_LEASE;
    observations->activity().set_client_input(binding.request, acknowledged, !acknowledged, acknowledged ? input.dropped_observations : pending.dropped_input);

    if (queued_selection && acknowledged && input.dropped_observations > pending.dropped_input) {
        cancel_world_pick(binding.request, "Minecraft selection stopped: click observations were lost; enable the mode again");
        return;
    }

    if (!acknowledged || input.sequence <= pending.input_sequence || input.request != binding.request) {
        return;
    }

    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto now_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());

    if (input.timestamp_ms > now_ms || now_ms - input.timestamp_ms > MAXIMUM_AGENT_CLICK_AGE_MS) {
        if (queued_selection) {
            cancel_world_pick(binding.request, "Minecraft selection stopped: stale click observation; enable the mode again");
        }

        return;
    }

    WorldTargetInput target{source, targeting_snapshot(pick_session), ClientCamera{input.origin, input.direction}, binding.entity, input.target, binding.block_or_entity};
    auto result = target_observed_world(target);

    if (binding.queues_targets() && result.selectable) {
        target.source = world_snapshot(pick_session);
        target.observed = targeting_snapshot(pick_session);

        const auto issue = world_target_unavailable(result, target);

        if (!issue.empty()) {
            result.selectable = false;
            result.message = issue;
        }
    } else if (binding.region) {
        const auto current_source = world_snapshot(pick_session);

        if (!current_source || !same_world_blocks(*source, *current_source)) {
            result.selectable = false;
            result.message = "Observed terrain changed during targeting";
        }
    }

    observations->activity().capture_client_target(binding.request, input.sequence, std::move(result));
    world_pick_snapshot();
}

}
