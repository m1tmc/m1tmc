// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"

#include "research/WorldTarget.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::steady_timer;
using boost::asio::error::address_in_use;
using boost::asio::ip::tcp;
using boost::system::error_code;
using boost::system::system_error;
using std::cout;
using std::expected;
using std::make_shared;
using std::make_unique;
using std::move;
using std::optional;
using std::osyncstream;
using std::runtime_error;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_CAPTURE_FILTER_DISPLAY_CHARACTERS = 160;
constexpr size_t MAXIMUM_SCRIPT_TRACE_LINES = 128;
constexpr size_t MAXIMUM_SCRIPT_TRACE_CHARACTERS = 1024;
constexpr uint64_t MAXIMUM_AGENT_CLICK_AGE_MS = 250;

string connection_address(const string& host, unsigned short port) {
    return (host.find(':') == string::npos ? host : '[' + host + ']') + ':' + to_string(port);
}

void cancel_deadline(steady_timer& deadline) {
    try {
        deadline.cancel();
    } catch (const system_error&) {
    }
}

void schedule_agent_key_expiry(const shared_ptr<AgentKeyStore>& store, const shared_ptr<steady_timer>& deadline) {
    const auto next_expiry = store->purge_expired();
    if (!next_expiry) {
        cancel_deadline(*deadline);
        return;
    }
    deadline->expires_at(*next_expiry);
    deadline->async_wait([store, deadline](const error_code& error) {
        if (!error) {
            schedule_agent_key_expiry(store, deadline);
        }
    });
}

}

ConnectionService::ConnectionService(ProxyOptions initial) : options(move(initial)) {
}

ConnectionService::~ConnectionService() {
    context.stop();
    stop_proxy();
}

void ConnectionService::set_block_observer(BlockObserver observer) {
    block_observer = move(observer);
    configure_block_observer();
}

void ConnectionService::set_packet_observer(ProxyServer::PacketObserver observer) {
    packet_observer = move(observer);
}

expected<uint64_t, string> ConnectionService::send_packet_draft(uint64_t session, const PacketHistoryEntry& source, const vector<std::byte>& payload) {
    if (!proxy) {
        return unexpected("Proxy stopped.");
    }
    return proxy->send_packet_draft(session, source, payload);
}

DraftWorkspaceSnapshot ConnectionService::draft_snapshot(uint64_t session) const {
    return proxy ? proxy->draft_snapshot(session) : DraftWorkspaceSnapshot{};
}

InterceptionSnapshot ConnectionService::interception_snapshot(uint64_t session) {
    return proxy ? proxy->interception_snapshot(session) : InterceptionSnapshot{};
}

string ConnectionService::interception_command(uint64_t session, const InterceptionCommand& command) {
    return proxy ? proxy->interception_command(session, command) : "Proxy stopped.";
}

FingerprintSnapshot ConnectionService::fingerprint_snapshot() const {
    return proxy ? proxy->fingerprint_snapshot() : FingerprintSnapshot{};
}

vector<SessionSnapshot> ConnectionService::session_snapshots() const {
    return proxy ? proxy->session_snapshots() : vector<SessionSnapshot>{};
}

uint64_t ConnectionService::next_session_number() const {
    return proxy ? proxy->next_session_number() : 0;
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
            if (observed && observed->protocol_generation == session.protocol_generation && session.protocol && observed->protocol == *session.protocol) {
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
        if (!session.can_observe_entities() || session.identity != binding.session || session.protocol != binding.protocol ||
            session.protocol_generation != binding.protocol_generation || !world || !world->dimension.available ||
            session.world_sequence != binding.world_sequence || world->dimension_sequence != binding.world_sequence || world->world_name != binding.dimension ||
            world->loss_epoch != binding.loss_epoch) {
            return unexpected("The selected connection, protocol or observed world changed before picking could start");
        }
        binding.after_sequence = session.observation_sequence;
        const auto drops = observations->dropped_events();
        const auto armed = observations->activity().arm_pick(move(binding));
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

expected<void, string> ConnectionService::capture_world_corner(
    uint64_t number, uint64_t request, const WorldTargetResult& result, std::size_t expected_corners) {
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
    const bool inactive = current.phase == WorldPickPhase::Idle || current.phase == WorldPickPhase::Cancelled || current.phase == WorldPickPhase::Unavailable;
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

void ConnectionService::finish_world_pick_disarm(WorldActivity& activity, const WorldPickSnapshot& current) {
    activity.cancel_pick(current.binding.request, current.message);
    input_lease_until = {};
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
    if (session == sessions.end() || !session->can_observe_entities() || session->identity != binding.session ||
        session->world_sequence != binding.world_sequence || !world || !world->dimension.available || world->session != binding.session ||
        world->protocol_generation != binding.protocol_generation || world->dimension_sequence != binding.world_sequence ||
        world->world_name != binding.dimension || world->loss_epoch != binding.loss_epoch || !observations->running() ||
        observations->dropped_events() != pick_dispatcher_drops) {
        cancel_world_pick(binding.request, "Pick cancelled: connection, world or observation continuity changed");
        return;
    }
    if (!current.target || !current.target->entity) {
        return;
    }
    const auto entity = entity_snapshot(pick_session, "id:" + to_string(*current.target->entity), false, 1);
    if (entity.entries.empty() || entity.entries.front().state != EntityState::Spawned ||
        entity.entries.front().generation != current.target->lifetime || entity.entries.front().world != current.target->world) {
        cancel_world_pick(binding.request, "Pick cancelled: the target entity was removed, replaced or lost from tracking");
    }
}

void ConnectionService::enable_entity_reference_preparation(EntityReferencePreparation::Generate generate) {
    if (!entity_references) {
        entity_references = make_unique<EntityReferencePreparation>(context, move(generate));
    }
}

std::string ConnectionService::entity_reference_release(uint64_t number) const {
    const auto source = world_snapshot(number);
    if (!source) {
        return {};
    }
    const auto* definition = get_protocol_definition(source->protocol);
    if (!definition) {
        return {};
    }
    const auto supports = [&](std::string_view release) {
        return std::ranges::find(definition->minecraft_releases, release) != definition->minecraft_releases.end();
    };
    if (!source->release.empty()) {
        return supports(source->release) ? source->release : std::string{};
    }
    const auto agent_release = input_status.find(source->session);
    if (agent_release != input_status.end() && agent_release->second.release_generation == source->protocol_generation &&
        (agent_release->second.report.flags & AgentInputConfigured) && supports(agent_release->second.report.release)) {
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
    auto result = proxy->viewpoint_snapshot(number, id, lifetime);
    if (!result.sample.available) {
        return result;
    }
    const auto terrain = observations ? observations->world_snapshot(result.session) : nullptr;
    if (!terrain || !terrain->dimension.available || terrain->protocol != result.protocol || terrain->protocol_generation != result.protocol_generation ||
        terrain->dimension_sequence != result.world_sequence || terrain->world_name != result.dimension) {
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

expected<uint64_t, string> ConnectionService::start_script(
    uint64_t number, std::string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission, const ExperimentInputs& inputs) {
    if (!number) {
        const auto parsed = parse_experiment_script(source);
        if (!parsed) {
            return unexpected(parsed.error());
        }
        if (event || experiment_requires_session(*parsed) || experiment_inputs_require_session(inputs)) {
            return unexpected("This workflow requires a compatible Minecraft connection.");
        }
        if (!experiment) {
            start_experiments();
        }
        return accept_script({0, ProtocolState::Play, parsed->protocol_version, false, false}, source, event, move(permission), inputs);
    }
    if (!proxy || !experiment) {
        return unexpected("Start the proxy before running a network workflow.");
    }
    for (const auto& session : proxy->session_snapshots()) {
        if (session.number == number) {
            return accept_script(session, source, event, move(permission), inputs);
        }
    }
    return unexpected("Connection is no longer active.");
}

expected<uint64_t, string> ConnectionService::accept_script(
    const SessionSnapshot& session, std::string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission, const ExperimentInputs& inputs) {
    const auto current_campaign = campaign_snapshot();
    if (current_campaign.status == PacketCampaignStatus::Running || current_campaign.status == PacketCampaignStatus::Stopping) {
        return unexpected("Stop the active campaign and wait for its queued write before starting a Script or Workflow run.");
    }
    if (!session.protocol ||
        (session.number && (event ? !event->eligible_session(session) : !session.ready || !session.encrypted || session.state != ProtocolState::Play))) {
        return unexpected("Execution requires an eligible observed event, or a ready encrypted Play session for ordinary scripts.");
    }
    const auto before = experiment->snapshot().run_id;
    const auto result = experiment->run(session.number, *session.protocol, source, event, move(permission), inputs);
    const auto after = experiment->snapshot();
    if (after.run_id == before) {
        return unexpected(result);
    }
    script_trace.clear();
    record_script_trace(result);
    return after.run_id;
}

expected<uint64_t, string> ConnectionService::arm_interception_rule(
    const SessionSnapshot& binding, std::string_view source, string name, ExecutionPermission permission) {
    if (!proxy) {
        return unexpected("Proxy stopped; rule not armed.");
    }
    const auto parsed = parse_experiment_script(source);
    if (!parsed || parsed->steps.size() != 1 || parsed->steps.front().action != ExperimentAction::Replace || !parsed->steps.front().input ||
        binding.protocol != parsed->protocol_version) {
        return unexpected(parsed ? "Expected one native interception rule matching the session protocol." : parsed.error());
    }
    const auto& step = parsed->steps.front();
    const auto rule = parse_packet_replacement_rule(*step.input);
    if (!rule) {
        return unexpected(rule.error());
    }
    PacketReplacementRequest request{step.packet};
    request.rule = *rule;
    return proxy->arm_interception_rule(binding, request, step.direction, step.wait_ms, move(name), move(permission));
}

void ConnectionService::disarm_interception_rule(const SessionSnapshot& binding, uint64_t id) {
    if (proxy) {
        proxy->disarm_interception_rule(binding, id);
    }
}

vector<PacketReplacementSnapshot> ConnectionService::interception_rules(uint64_t session) {
    return proxy ? proxy->interception_rules(session) : vector<PacketReplacementSnapshot>{};
}

string ConnectionService::stop_script(uint64_t run_id) {
    if (!experiment || !experiment->snapshot().active()) {
        return "No script is running.";
    }
    if (run_id && experiment->snapshot().run_id != run_id) {
        return "Run no longer matches. The current script was not stopped.";
    }
    const auto message = experiment->stop();
    record_script_trace(message);
    return message;
}

ExperimentSnapshot ConnectionService::script_snapshot() const {
    if (experiment && experiment->snapshot().run_id) {
        return experiment->snapshot();
    }
    return {};
}

void ConnectionService::record_script_trace(const string& line) {
    if (script_trace.size() == MAXIMUM_SCRIPT_TRACE_LINES) {
        script_trace.erase(script_trace.begin());
    }
    script_trace.push_back(line.substr(0, MAXIMUM_SCRIPT_TRACE_CHARACTERS));
    const auto phase = experiment ? experiment->phase() : ExperimentPhase::Idle;
    const bool failed = phase == ExperimentPhase::Failed || phase == ExperimentPhase::TimedOut;
    osyncstream(cout) << (failed ? "[ERROR] [Experiment] " : "[INFO] [Experiment] ") << line << '\n';
}

void ConnectionService::start_capture(bool exclusive) {
    if (!options.capture_path) {
        return;
    }
    const auto opened = create_play_packet_capture_writer(*options.capture_path, options.capture, exclusive);
    if (!opened) {
        throw runtime_error("Could not open Play packet capture file: " + options.capture_path->string());
    }
    capture = *opened;
    const auto payload = options.capture.payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
    cout << "Capturing Play packets to " << options.capture_path->string() << ".\n";
    cout << "Capture schema 3, payload=" << payload << ", max bytes=" << options.capture.maximum_bytes << " (0=unlimited).\n";
}

void ConnectionService::start_agent() {
    if (!options.agent_socket) {
        return;
    }
    input_status.clear();
    keys = make_shared<AgentKeyStore>();
    agent_key_deadline = make_shared<steady_timer>(context);
    try {
        agent = make_unique<AgentKeyReceiver>(context, *options.agent_socket, [store = keys, deadline = agent_key_deadline](AgentKey key) {
            const auto process_identifier = key.process_identifier;
            const bool accepted = store->store(move(key));
            key.clear_secret();
            schedule_agent_key_expiry(store, deadline);
            if (accepted) {
                osyncstream(cout) << "[INFO] [Agent] Registered Minecraft login secret from JVM PID " << process_identifier << ".\n";
            } else {
                osyncstream(cout) << "[WARN] [Agent] Rejected conflicting, invalid or excess agent login secret from JVM PID " << process_identifier << ".\n";
            }
            return accepted;
        });
        agent->set_input_handler([this](const AgentInput& input) { return handle_agent_input(input); });
        agent->set_input_status_handler([this](const AgentInputStatus& status) { return handle_agent_input_status(status); });
        agent->start();
    } catch (const system_error& failure) {
        string message = "Java-agent socket '" + options.agent_socket->string() + "': " + failure.code().message() + '.';
        if (failure.code() == address_in_use) {
            message += " Another proxy may be using this path, or a socket file remains from an earlier run. Stop other proxies and check that the path is unused before removing a leftover socket.";
        }
        throw runtime_error(message);
    }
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
    const bool new_release = state.release_generation != found->protocol_generation || state.report.release != report.release ||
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
    const auto detail = "Agent input: release " + report.release + " | capabilities " + to_string(report.flags) + " | failure " +
        to_string(report.failure) + " | status sequence " + to_string(report.sequence);
    if (report.failure) {
        return {WorldInputReadiness::HookUnavailable, detail};
    }
    if (now - state.contact >= AGENT_INPUT_LEASE) {
        return {WorldInputReadiness::CommunicationUnavailable, detail};
    }
    const bool confirmed = now - state.confirmed < AGENT_INPUT_LEASE && state.protocol_generation == session->protocol_generation &&
        state.world_sequence == session->world_sequence;
    constexpr auto hooks = AgentInputConfigured | AgentInputMouseHook | AgentInputDisconnectHook | AgentInputTargetHook | AgentInputAccess;
    constexpr auto context = AgentInputContext | AgentInputTargetFrame;
    if (report.sequence && (report.flags & hooks) != hooks) {
        return {WorldInputReadiness::Preparing, detail};
    }
    if (!confirmed || (report.sequence && (report.flags & context) != context)) {
        return {WorldInputReadiness::ContextUnavailable, detail};
    }
    return {WorldInputReadiness::Ready, detail};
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
    if (!source || source->session != *owner || !protocol ||
        std::ranges::find(protocol->minecraft_releases, input.release) == protocol->minecraft_releases.end()) {
        return {input_control.revision, 0};
    }

    const auto observed = input.target ? targeting_snapshot(pick_session) : EntityTargetSnapshot{};
    advance_agent_pick(input, pending, source);

    auto reply = input_control;
    if (!input.target || !observed.player || !observed.player->reliable_lifetime ||
        observed.session != source->session || observed.world_sequence != source->dimension_sequence ||
        observed.player->id != input.target->player_id || !client_target_dimension_matches(*input.target, *source)) {
        return reply;
    }
    reply.world_sequence = source->dimension_sequence;
    if (input.target->kind != ClientTargetKind::Entity) {
        return reply;
    }
    const auto entity = std::ranges::find_if(observed.entities, [&](const auto& candidate) {
        return candidate.id == input.target->entity_id && candidate.world == observed.world;
    });
    if (entity != observed.entities.end() && entity->reliable_lifetime &&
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
    if (!world || !view.local_player || view.local_player->state != EntityState::Spawned ||
        view.local_player->observation_gaps.contains("lifetime") || view.session != world->session ||
        view.world_sequence != world->dimension_sequence || view.local_player->id != input.target->player_id ||
        !client_target_dimension_matches(*input.target, *world) || owner.protocol_generation != world->protocol_generation) {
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
    const bool queued_selection = binding.region || binding.entity;
    const bool acknowledged = input.control_revision == input_control.revision && input.active_request == binding.request;
    if (queued_selection && pending.client_input && !acknowledged) {
        return;
    }
    input_lease_until = std::chrono::steady_clock::now() + AGENT_INPUT_LEASE;
    observations->activity().set_client_input(binding.request, acknowledged, !acknowledged,
        acknowledged ? input.dropped_observations : pending.dropped_input);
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

    WorldTargetInput target{source, targeting_snapshot(pick_session), ClientCamera{input.origin, input.direction}, binding.entity, input.target};
    auto result = target_observed_world(target);
    if (binding.entity && result.selectable) {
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
    observations->activity().capture_client_target(binding.request, input.sequence, move(result));
    world_pick_snapshot();
}

void ConnectionService::start_events() {
    start_javascript();
    JavaScriptRuntime::PacketSink javascript_sink;
    JavaScriptRuntime::SessionSink javascript_sessions;
    JavaScriptRuntime::LossSink javascript_loss;
#ifdef M1TMC_HAS_JAVASCRIPT
    if (javascript) {
        javascript_sink = javascript->packet_sink();
        javascript_sessions = javascript->session_sink();
        javascript_loss = javascript->loss_sink();
    }
#endif
    if (observations) {
        retained_pick = world_pick_snapshot();
    }
    ConnectionObservations::Outputs outputs{
        options.play_log, capture, move(javascript_sink), move(javascript_sessions), move(javascript_loss), javascript_reporter};
    if (entity_references) {
        outputs.entity_release = [this](const WorldBlockObservation& observed) { prepare_entity_references(observed); };
    }
    observations = make_unique<ConnectionObservations>(context, move(outputs));
    configure_block_observer();
}

void ConnectionService::configure_block_observer() {
    if (!observations) {
        return;
    }
    if (!block_observer) {
        observations->set_block_observer({});
        return;
    }
    observations->set_block_observer([this](const WorldBlockObservation& observed) {
        for (const auto& session : session_snapshots()) {
            if (session.identity == observed.session) {
                block_observer(session.number, observed);
                break;
            }
        }
    });
}

void ConnectionService::start_experiments() {
    const auto read_session = [this](uint64_t number) -> optional<SessionSnapshot> {
        if (proxy) {
            for (const auto& session : proxy->session_snapshots()) {
                if (session.number == number) {
                    return session;
                }
            }
        }
        return {};
    };
    if (!experiment) {
        const auto send_packet = [this](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            return proxy ? proxy->script_send(session, packet, direction) : unexpected("Proxy stopped.");
        };
        const auto replace_packet = [this](uint64_t session, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout,
                                        ReplacementCompletion completion, ExecutionPermission permission) -> expected<void, string> {
            return proxy ? proxy->script_replace(session, packet, direction, timeout, move(completion), move(permission)) : unexpected("Proxy stopped.");
        };
        const auto cancel_replacement = [this](uint64_t session) {
            if (proxy) {
                proxy->cancel_script_replacement(session);
            }
        };
        const auto read_entity = [this](uint64_t session, std::int32_t id) -> optional<EntityRecord> {
            auto snapshot = proxy ? proxy->entity_snapshot(session, "id:" + to_string(id), false, 1) : EntitySnapshot{};
            return snapshot.entries.empty() ? std::nullopt : optional<EntityRecord>{move(snapshot.entries.front())};
        };
        experiment = make_unique<ExperimentRunner>(
            context, send_packet, [this](const string& line) { record_script_trace(line); }, replace_packet, cancel_replacement, read_session, read_entity,
            [this](uint64_t session) { return world_snapshot(session); },
            [this](const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) -> expected<void, string> {
                return proxy ? proxy->set_network_delay(binding, c2s, s2c, move(valid)) : unexpected("Proxy stopped.");
            });
    }
    if (!proxy) {
        return;
    }
    ProxyServer* server = proxy.get();
    campaign_replay_source = true;
    retained_campaign = {};
    const auto send_case = [this, server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t source_sequence) {
        return server->script_send(session, packet, direction, campaign_replay_source && source_sequence ? optional<uint64_t>(source_sequence) : std::nullopt);
    };
    campaign = make_unique<PacketCampaignRunner>(context, send_case, read_session);
    const auto generation = startup_generation;
    proxy->set_packet_observer(
        [this, generation, script = experiment->observer(), cases = campaign->observer()](uint64_t number, const PlayPacketEvent& event) {
            if (generation != startup_generation) {
                return;
            }
            script(number, event);
            cases(number, event);
            const auto observer = packet_observer;
            if (observer) {
                observer(number, event);
            }
        });
    proxy->set_session_closed_observer([this, generation, script = experiment->closed_observer(), cases = campaign->closed_observer()](uint64_t number) {
        if (generation == startup_generation) {
            script(number);
            cases(number);
        }
    });
}

vector<string> ConnectionService::status_lines() const {
    vector<string> lines;
#ifdef M1TMC_HAS_JAVASCRIPT
    if (javascript) {
        const auto script = javascript->snapshot();
        lines.push_back("JavaScript: " + string(script.accepting_events ? "observing" : "stopped") + " | processed " + to_string(script.processed_packets) +
            " | dropped " + to_string(script.dropped_packets) + " | log drops " + to_string(script.dropped_messages));
        lines.push_back("JavaScript sources: " + to_string(script.loaded_source_files) + " files | " + to_string(script.loaded_source_bytes) +
            " bytes | pending timers " + to_string(script.pending_timers));
    }
#endif
    if (!capture) {
        lines.push_back("Capture: off | output drops " + to_string(observations ? observations->dropped_events() : 0));
    } else {
        const auto status = capture->status();
        string state;
        switch (status.state) {
            case CaptureState::Active:
                state = "active";
                break;
            case CaptureState::LimitReached:
                state = "stopped (size limit)";
                break;
            case CaptureState::Failed:
                state = "FAILED";
                break;
        }
        const auto limit = status.options.maximum_bytes ? to_string(status.options.maximum_bytes) : "unlimited";
        lines.push_back("Capture: " + state + " | " + to_string(status.bytes) + "/" + limit + " bytes");
        lines.push_back("File: " + options.capture_path->string());
        lines.push_back("Records: " + to_string(status.records) + " | filtered events: " + to_string(status.filtered));
        const auto payload = status.options.payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
        string direction = "both";
        if (status.options.direction) {
            direction = *status.options.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        }
        lines.push_back("Payload: " + string(payload) + " | direction: " + direction);
        string identifiers = "Packet IDs: ";
        if (status.options.packet_ids.empty()) {
            identifiers += "all";
        } else {
            for (const auto id : status.options.packet_ids) {
                if (identifiers.size() > MAXIMUM_CAPTURE_FILTER_DISPLAY_CHARACTERS) {
                    identifiers += " ...";
                    break;
                }
                identifiers += to_string(id) + " ";
            }
        }
        lines.push_back(move(identifiers));
        lines.push_back("Byte/record counters cover complete records accepted by the stream, possibly buffered.");
    }
    const auto progress = observations ? observations->progress() : PlayPacketDispatchProgress{};
    for (const auto& session : session_snapshots()) {
        const auto status = world_input_status(session.number);
        if (!status.diagnostic.empty()) {
            lines.push_back("Connection " + session.identity + " | " + status.diagnostic);
        }
        if (auto reference = entity_reference_status(session.number); !reference.empty()) {
            lines.push_back(move(reference));
        }
    }
    lines.push_back("World observation: accepted " + to_string(progress.accepted) + " | completed " + to_string(progress.completed) +
        " | last sequence " + to_string(progress.last_sequence) + " | queued " + to_string(progress.queued_events) +
        " / " + to_string(progress.queued_bytes) + " bytes");
    lines.push_back("Output events dropped: " + to_string(observations ? observations->dropped_events() : 0) +
        " | sink failures: " + to_string(observations ? observations->sink_failures() : 0));
    if (proxy) {
        for (const auto& failure : proxy->network_delay_errors()) {
            lines.push_back(failure);
        }
    }
    if (proxy || connection_status.state == ProxyConnectionState::Starting) {
        lines.push_back("Server address: " + connection_address(options.target_host, options.target_port));
    }
    lines.push_back("Packet logs: " + string(options.play_log == PlayLogMode::All ? "all packets" : options.play_log == PlayLogMode::Important ? "important packets" : "no packet logs"));
    lines.push_back("Output queue: " + to_string(observations ? observations->pending_chunks() : 0) + " pending chunk observations");
    if (campaign) {
        const auto current = campaign->snapshot();
        if (current.run_id) {
            lines.push_back("Campaign: " + string(packet_campaign_status_name(current.status)) + " | session " + to_string(current.session));
        } else {
            lines.push_back("Campaign: idle");
        }
        if (!current.message.empty()) {
            lines.push_back(current.message);
        }
    }
    return lines;
}

void ConnectionService::stop_proxy() {
    const bool ending_observations = observations && observations->running();
    cancel_world_pick(0, "Pick cancelled: proxy stopped");
    cancel_startup();

    stop_javascript();
    if (experiment) {
        stop_script();
    }
    if (campaign) {
        campaign->stop();
    }
    if (proxy) {
        proxy->stop();
    }

    agent.reset();
    if (agent_key_deadline) {
        cancel_deadline(*agent_key_deadline);
    }
    if (keys) {
        keys->clear();
    }
    if (observations) {
        observations->stop();
    }
    report_javascript();
    javascript_reporter = {};
    javascript.reset();

    string summary;
    if (capture && !capture->flush()) {
        osyncstream(cout) << "[ERROR] [Capture] Play packet capture flush failed; the capture may be incomplete.\n";
        summary = "Capture flush failed; the capture may be incomplete.";
    }
    const auto drops = ending_observations ? observations->dropped_events() : 0;
    const auto failures = ending_observations ? observations->sink_failures() : 0;
    if (drops || failures) {
        osyncstream(cout) << "[WARN] [Output] Event output summary: " << drops << " dropped, " << failures << " sink failures.\n";
        summary +=
            " Output events dropped: " + to_string(drops) + "; sink failures: " + to_string(failures) + '.';
    }
    if (campaign) {
        const auto current = campaign->snapshot();
        if (current.run_id) {
            campaign->closed_observer()(current.session);
            retained_campaign = campaign->snapshot();
        }
    }
    campaign.reset();
    if (proxy) {
        osyncstream(cout) << "[INFO] [Listener] Local listener stopped.\n";
    }
    proxy.reset();
    agent_key_deadline.reset();
    keys.reset();
    capture.reset();

    connection_status = {};
    connection_status.message = summary.empty() ? "Proxy stopped." : move(summary);
    on_stopped();
}

expected<void, string> ConnectionService::begin_start(const ProxySettings& settings) {
    return begin_start_with_log(settings, {});
}

expected<void, string> ConnectionService::begin_start(const ProxySettings& settings, PlayLogMode log) {
    return begin_start_with_log(settings, log);
}

expected<void, string> ConnectionService::begin_start_with_log(const ProxySettings& settings, std::optional<PlayLogMode> log) {
    if (connection_status.state != ProxyConnectionState::Stopped) {
        return unexpected("Stop the current proxy before starting another.");
    }
    auto parsed = parse_proxy_settings(settings);
    if (!parsed) {
        return unexpected(parsed.error());
    }
    if (parsed->capture_path) {
        std::error_code error;
        const bool exists = std::filesystem::exists(*parsed->capture_path, error);
        if (error || exists) {
            return unexpected("Choose a new capture file path; an existing capture will not be overwritten.");
        }
    }
    parsed->script_path = options.script_path;
    if (log) {
        parsed->play_log = *log;
    }
    options = move(*parsed);
    connection_status = {
        .state = ProxyConnectionState::Starting,
        .server = connection_address(options.target_host, options.target_port),
        .listen = connection_address(options.listen.address().to_string(), options.listen.port()),
        .message = "Resolving server address...",
        .mode = settings.mode,
        .agent_socket = settings.agent_socket,
        .capture = settings.capture_enabled ? settings.capture_path : "Off",
    };

    const auto generation = ++startup_generation;
    resolver = make_unique<tcp::resolver>(context);
    startup_deadline = make_unique<steady_timer>(context);
    startup_deadline->expires_after(ProxyTimeouts{}.connect);
    startup_deadline->async_wait([this, generation](const error_code& error) {
        if (!error && generation == startup_generation) {
            fail_startup("Server address lookup timed out. Check the address and try again.");
        }
    });
    resolver->async_resolve(options.target_host, to_string(options.target_port), [this, generation](const error_code& error, const tcp::resolver::results_type& targets) {
        handle_resolved_target(error, targets, generation);
    });
    return {};
}

void ConnectionService::handle_resolved_target(const error_code& error, const tcp::resolver::results_type& targets, uint64_t generation) {
    if (generation != startup_generation) {
        return;
    }
    if (error || targets.empty()) {
        fail_startup("Could not resolve the server address. Check Settings and try again.");
        return;
    }

    cancel_startup();
    try {
        start_interactive_listener({options.target_host, options.target_port, targets.begin()->endpoint()});
    } catch (const std::exception& failure) {
        fail_startup("Could not start proxy: ", failure.what());
    }
}

void ConnectionService::start_interactive_listener(const UpstreamTarget& target) {
    try {
        prepare_listener(target, true);
    } catch (const system_error& failure) {
        if (failure.code() != address_in_use) {
            throw;
        }
        throw runtime_error("Local port " + to_string(options.listen.port()) + " is already in use. Choose another Local port in Settings.");
    }

    proxy->enable_history();
    start_experiments();
    on_started();
    proxy->start();
    const auto endpoint = proxy->listen_endpoint();
    connection_status.listen = connection_address(endpoint.address().to_string(), endpoint.port());
    connection_status.state = ProxyConnectionState::Listening;
    connection_status.message = "Proxy listening. Connect Minecraft to " + connection_status.listen + '.';
}

void ConnectionService::fail_startup(std::string_view message, std::string_view detail) {
    stop_proxy();
    connection_status.message.assign(message);
    connection_status.message.append(detail);
    osyncstream(cout) << "[ERROR] [Listener] " << connection_status.message << '\n';
}

void ConnectionService::prepare_listener(const UpstreamTarget& target, bool exclusive_capture) {
    start_capture(exclusive_capture);
    start_agent();
    start_events();
    proxy = make_unique<ProxyServer>(context, options.listen, target, options.mode, observations->dispatcher(), keys);
}

void ConnectionService::cancel_startup() {
    ++startup_generation;
    if (resolver) {
        resolver->cancel();
        resolver.reset();
    }
    if (startup_deadline) {
        cancel_deadline(*startup_deadline);
        startup_deadline.reset();
    }
}

expected<void, string> ConnectionService::set_network_delay(const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) {
    return proxy ? proxy->set_network_delay(binding, c2s, s2c, move(valid)) : unexpected("Proxy stopped.");
}

}
