#include "app/ConnectionService.hpp"
#include "research/WorldTarget.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::ip::tcp;
using boost::asio::error::address_in_use;
using boost::asio::steady_timer;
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

void cancel_agent_key_deadline(steady_timer& deadline) {
    try {
        deadline.cancel();
    } catch (const system_error&) {
    }
}

void schedule_agent_key_expiry(const shared_ptr<AgentKeyStore>& store, const shared_ptr<steady_timer>& deadline) {
    const auto next_expiry = store->purge_expired();
    if (!next_expiry) {
        cancel_agent_key_deadline(*deadline);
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

ConnectionService::ConnectionService(ProxyOptions initial) : options(move(initial)) {}

ConnectionService::~ConnectionService() {
    context.stop();
    stop_proxy();
}

void ConnectionService::set_block_observer(BlockObserver observer) {
    block_observer = move(observer);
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

vector<SessionSnapshot> ConnectionService::session_snapshots() const {
    return proxy ? proxy->session_snapshots() : vector<SessionSnapshot>{};
}

uint64_t ConnectionService::next_session_number() const {
    return proxy ? proxy->next_session_number() : 0;
}

size_t ConnectionService::pending_world_chunks() const {
    return events ? events->pending_chunks() : 0;
}

shared_ptr<const WorldSnapshot> ConnectionService::world_snapshot(uint64_t number) const {
    if (!worlds) {
        return {};
    }
    for (const auto& session : session_snapshots()) {
        if (session.number == number && session.state == ProtocolState::Play && session.inspecting) {
            const auto observed = worlds->snapshot(session.identity);
            if (observed && observed->protocol_generation == session.protocol_generation && session.protocol && observed->protocol == *session.protocol) {
                return observed;
            }
            return {};
        }
    }
    return {};
}

shared_ptr<const WorldActivitySnapshot> ConnectionService::world_activity_snapshot(const string& identity, uint64_t generation) const {
    return activity ? activity->snapshot(identity, generation, events ? events->dropped_events() : activity_dispatcher_drops,
        events ? events->sink_failures() : activity_dispatcher_failures) : nullptr;
}

expected<void, string> ConnectionService::arm_world_pick(uint64_t number, WorldPickBinding binding) {
    if (!activity || !events) {
        return unexpected("Start an inspectable Minecraft connection before picking");
    }
    const auto world = world_snapshot(number);
    for (const auto& session : session_snapshots()) {
        if (session.number != number) {
            continue;
        }
        if (!session.can_observe_entities() || session.identity != binding.session || session.protocol != binding.protocol
            || session.protocol_generation != binding.protocol_generation || !world || !world->dimension.available
            || session.world_sequence != binding.world_sequence || world->dimension_sequence != binding.world_sequence
            || world->world_name != binding.dimension || world->loss_epoch != binding.loss_epoch) {
            return unexpected("The selected connection, protocol or observed world changed before picking could start");
        }
        binding.after_sequence = session.observation_sequence;
        const auto drops = events->dropped_events();
        const auto armed = activity->arm_pick(move(binding));
        if (armed) {
            pick_session = number;
            pick_dispatcher_drops = drops;
        }
        return armed;
    }
    return unexpected("The selected Minecraft connection is no longer available");
}

expected<void, string> ConnectionService::capture_world_corner(uint64_t number, uint64_t request, const WorldTargetResult& result, std::size_t expected_corners) {
    if (!activity) {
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
            return activity->capture_look_corner(request, checked, expected_corners, session.observation_sequence);
        }
    }
    return unexpected("The intended live connection is no longer available");
}

void ConnectionService::cancel_world_pick(uint64_t request, const string& reason) {
    if (activity) {
        activity->cancel_pick(request, reason);
    }
}

WorldPickSnapshot ConnectionService::world_pick_snapshot() const {
    if (!activity) {
        return {};
    }
    auto current = activity->pick_snapshot();
    if (current.phase != WorldPickPhase::Waiting && current.phase != WorldPickPhase::Observed) {
        return current;
    }
    const auto world = world_snapshot(pick_session);
    const auto& binding = current.binding;
    const auto sessions = session_snapshots();
    const auto session = std::find_if(sessions.begin(), sessions.end(), [this](const auto& value) { return value.number == pick_session; });
    if (session == sessions.end() || !session->can_observe_entities() || session->identity != binding.session || session->world_sequence != binding.world_sequence
        || !world || !world->dimension.available || world->session != binding.session || world->protocol_generation != binding.protocol_generation
        || world->dimension_sequence != binding.world_sequence || world->world_name != binding.dimension || world->loss_epoch != binding.loss_epoch
        || !events || events->dropped_events() != pick_dispatcher_drops) {
        activity->cancel_pick(binding.request, "Pick cancelled: connection, world or observation continuity changed");
    } else if (current.target && current.target->entity) {
        const auto entity = entity_snapshot(pick_session, "id:" + to_string(*current.target->entity), false, 1);
        if (entity.entries.empty() || entity.entries.front().state != EntityState::Spawned || entity.entries.front().generation != current.target->lifetime
            || entity.entries.front().world != current.target->world) {
            activity->cancel_pick(binding.request, "Pick cancelled: the target entity was removed, replaced or lost from tracking");
        }
    }
    return activity->pick_snapshot();
}

EntityTargetSnapshot ConnectionService::targeting_snapshot(uint64_t number) const {
    return proxy ? proxy->targeting_snapshot(number) : EntityTargetSnapshot{};
}

EntitySnapshot ConnectionService::entity_snapshot(uint64_t number, std::string_view filter, bool include_removed, std::size_t maximum_entries) const {
    return proxy ? proxy->entity_snapshot(number, filter, include_removed, maximum_entries) : EntitySnapshot{};
}

EntityHistorySnapshot ConnectionService::entity_history_snapshot(uint64_t number, std::int32_t id, uint64_t generation) const {
    return proxy ? proxy->entity_history_snapshot(number, id, generation) : EntityHistorySnapshot{};
}

optional<EntityAliasServer> ConnectionService::entity_alias_server(uint64_t number) const {
    return proxy ? proxy->entity_alias_server(number) : std::nullopt;
}

expected<uint64_t, string> ConnectionService::start_script(uint64_t number, std::string_view source, const ExperimentEventInvocation* event, ReplacementPermission permission) {
    if (!number) {
        const auto parsed = parse_experiment_script(source);
        if (!parsed) {
            return unexpected(parsed.error());
        }
        if (event || experiment_requires_session(*parsed)) {
            return unexpected("This workflow requires a compatible Minecraft connection.");
        }
        if (!experiment) {
            start_experiments();
        }
        return accept_script({0, ProtocolState::Play, parsed->protocol_version, false, false}, source, event, move(permission));
    }
    if (!proxy || !experiment) {
        return unexpected("Start the proxy before running a network workflow.");
    }
    for (const auto& session : proxy->session_snapshots()) {
        if (session.number == number) {
            return accept_script(session, source, event, move(permission));
        }
    }
    return unexpected("Connection is no longer active.");
}

expected<uint64_t, string> ConnectionService::accept_script(const SessionSnapshot& session, std::string_view source, const ExperimentEventInvocation* event, ReplacementPermission permission) {
    if (!session.protocol || (session.number && (event ? !event->eligible_session(session)
        : !session.ready || !session.encrypted || session.state != ProtocolState::Play))) {
        return unexpected("Execution requires an eligible observed event, or a ready encrypted Play session for ordinary scripts.");
    }
    const auto before = experiment->snapshot().run_id;
    const auto result = experiment->run(session.number, *session.protocol, source, event, move(permission));
    const auto after = experiment->snapshot();
    if (after.run_id == before) {
        return unexpected(result);
    }
    script_trace.clear();
    record_script_trace(result);
    return after.run_id;
}

expected<uint64_t, string> ConnectionService::arm_interception_rule(const SessionSnapshot& binding, std::string_view source, string name, ReplacementPermission permission) {
    if (!proxy) {
        return unexpected("Proxy stopped; rule not armed.");
    }
    const auto parsed = parse_experiment_script(source);
    if (!parsed || parsed->steps.size() != 1 || parsed->steps.front().action != ExperimentAction::Replace || !parsed->steps.front().input
        || binding.protocol != parsed->protocol_version) {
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
    osyncstream(cout) << line << '\n';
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
    keys = make_shared<AgentKeyStore>();
    agent_key_deadline = make_shared<steady_timer>(context);
    try {
        agent = make_unique<AgentKeyReceiver>(context, *options.agent_socket, [store = keys, deadline = agent_key_deadline](AgentKey key) {
            const auto process_identifier = key.process_identifier;
            const bool accepted = store->store(move(key));
            key.clear_secret();
            schedule_agent_key_expiry(store, deadline);
            if (accepted) {
                osyncstream(cout) << "Registered Minecraft login secret from JVM PID " << process_identifier << ".\n";
            } else {
                osyncstream(cout) << "Rejected conflicting, invalid or excess agent login secret from JVM PID " << process_identifier << ".\n";
            }
            return accepted;
        });
        agent->start();
    } catch (const system_error& failure) {
        string message = "Java-agent socket '" + options.agent_socket->string() + "': " + failure.code().message() + '.';
        if (failure.code() == address_in_use) {
            message += " Another proxy may be using this path, or a socket file remains from an earlier run. Stop other proxies and check that the path is unused before removing a leftover socket.";
        }
        throw runtime_error(message);
    }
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
    activity = make_shared<WorldActivity>();
    activity_dispatcher_drops = 0;
    activity_dispatcher_failures = 0;
    WorldTracker::Observer world_observer;
    {
        const auto generation = startup_generation;
        auto pending = make_shared<std::atomic<size_t>>(0);
        auto lost = make_shared<std::atomic<bool>>(false);
        world_observer = [this, generation, pending, lost, retained = activity, forward = static_cast<bool>(block_observer)](WorldBlockObservation observed) {
            retained->record(observed);
            if (!forward) {
                return;
            }
            if (observed.changes.empty() && !observed.action && (observed.packet_name == "map_chunk" || observed.packet_name == "update_view_position")) {
                return;
            }
            if (pending->fetch_add(1) >= 32) {
                --*pending;
                *lost = true;
                return;
            }
            boost::asio::post(context, [this, generation, pending, lost, observed = move(observed)] {
                --*pending;
                if (generation != startup_generation || !worlds) {
                    return;
                }
                if (lost->exchange(false)) {
                    worlds->record_loss();
                }
                if (block_observer) {
                    for (const auto& session : session_snapshots()) {
                        if (session.identity == observed.session) {
                            block_observer(session.number, observed);
                            break;
                        }
                    }
                }
            });
        };
    }
    worlds = make_shared<WorldTracker>(WorldTrackerLimits{}, move(world_observer));
    events = make_shared<PlayPacketEventDispatcher>([log = options.play_log, writer = capture, javascript_sink, world = worlds, retained = activity](const PlayPacketEvent& event) mutable {
        retained->record(event);
        world->record(event);
        if (javascript_sink) {
            javascript_sink(event);
        }
        if (event.dropped_events_before) {
            osyncstream(cout) << "Event output queue overflow: " << event.dropped_events_before << " packet events were lost.\n";
        }
        log_play_packet_event(event, log);
        if (!writer) {
            return;
        }
        const auto written = writer->write(event);
        if (written) {
            return;
        }
        if (written.error() == PlayPacketCaptureError::SizeLimitReached) {
            osyncstream(cout) << "Capture size limit reached; file capture stopped. Proxy remains active.\n";
        } else {
            osyncstream(cout) << "Play packet capture failed; file capture has been disabled.\n";
        }
        writer.reset();
    }, [world = worlds, report = javascript_reporter, delayed = 0u](size_t pending_chunks) mutable {
        if (pending_chunks <= 2 || ++delayed >= 8) {
            world->poll();
            delayed = 0;
        }
        if (report) {
            report();
        }
    }, javascript_sessions, [world = worlds, javascript_loss](bool lifecycle) {
        if (!lifecycle) {
            world->record_loss();
        }
        if (javascript_loss) {
            javascript_loss(lifecycle);
        }
    }, std::chrono::milliseconds{16});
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
        const auto replace_packet = [this](uint64_t session, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout, ReplacementCompletion completion, ReplacementPermission permission) -> expected<void, string> {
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
        experiment = make_unique<ExperimentRunner>(context, send_packet, [this](const string& line) { record_script_trace(line); }, replace_packet, cancel_replacement, read_session, read_entity, [this](uint64_t session) { return world_snapshot(session); });
    }
    if (!proxy) {
        return;
    }
    ProxyServer* server = proxy.get();
    const auto send_case = [server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t source_sequence) {
        return server->script_send(session, packet, direction, source_sequence);
    };
    campaign = make_unique<PacketCampaignRunner>(context, send_case, read_session);
    const auto generation = startup_generation;
    proxy->set_packet_observer([this, generation, script = experiment->observer(), cases = campaign->observer()](uint64_t number, const PlayPacketEvent& event) {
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
        lines.push_back("JavaScript: " + string(script.accepting_events ? "observing" : "stopped")
            + " | processed " + to_string(script.processed_packets) + " | dropped " + to_string(script.dropped_packets)
            + " | log drops " + to_string(script.dropped_messages));
        lines.push_back("JavaScript sources: " + to_string(script.loaded_source_files) + " files | " + to_string(script.loaded_source_bytes)
            + " bytes | pending timers " + to_string(script.pending_timers));
    }
#endif
    if (!capture) {
        lines.push_back("Capture: off | output drops " + to_string(events ? events->dropped_events() : 0));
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
    lines.push_back("Output events dropped: " + to_string(events ? events->dropped_events() : 0) + " | sink failures: " + to_string(events ? events->sink_failures() : 0));
    lines.push_back("Target: " + options.target_host + ":" + to_string(options.target_port));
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
    cancel_world_pick(0, "Pick cancelled: proxy stopped");
    string summary;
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
    if (agent) {
        agent->stop();
    }
    if (agent_key_deadline) {
        cancel_agent_key_deadline(*agent_key_deadline);
    }
    if (keys) {
        keys->clear();
    }
    if (events) {
        events->close();
        activity_dispatcher_drops = events->dropped_events();
        activity_dispatcher_failures = events->sink_failures();
    }
    if (worlds) {
        worlds->stop();
    }
    report_javascript();
    javascript_reporter = {};
    javascript.reset();
    if (capture && !capture->flush()) {
        osyncstream(cout) << "Play packet capture flush failed; the capture may be incomplete.\n";
        summary = "Capture flush failed; the capture may be incomplete.";
    }
    if (events && (events->dropped_events() || events->sink_failures())) {
        osyncstream(cout) << "Event output summary: " << events->dropped_events() << " dropped, " << events->sink_failures() << " sink failures.\n";
        summary += " Output events dropped: " + to_string(events->dropped_events()) + "; sink failures: " + to_string(events->sink_failures()) + '.';
    }
    campaign.reset();
    proxy.reset();
    agent.reset();
    agent_key_deadline.reset();
    keys.reset();
    events.reset();
    worlds.reset();
    capture.reset();
    connection_status = {};
    connection_status.message = summary.empty() ? "Proxy stopped." : move(summary);
    on_stopped();
}

expected<void, string> ConnectionService::begin_start(const ProxySettings& settings, PlayLogMode log) {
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
    options = move(*parsed);
    options.play_log = log;
    const auto listen_address = options.listen.address().to_string();
    const auto listen_host = options.listen.address().is_v6() ? '[' + listen_address + ']' : listen_address;
    connection_status = {};
    connection_status.state = ProxyConnectionState::Starting;
    connection_status.server = options.target_host + ':' + to_string(options.target_port);
    connection_status.listen = listen_host + ':' + to_string(options.listen.port());
    connection_status.message = "Resolving server address...";
    connection_status.mode = settings.mode;
    connection_status.agent_socket = settings.agent_socket;
    connection_status.capture = "Off";
    if (settings.capture_enabled) {
        connection_status.capture = settings.capture_path;
    }
    const auto generation = ++startup_generation;
    resolver = make_unique<tcp::resolver>(context);
    startup_deadline = make_unique<steady_timer>(context);
    startup_deadline->expires_after(ProxyTimeouts{}.connect);
    startup_deadline->async_wait([this, generation](const error_code& error) {
        if (!error && generation == startup_generation) {
            stop_proxy();
            connection_status.message = "Server address lookup timed out. Check the address and try again.";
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
        stop_proxy();
        connection_status.message = "Could not resolve the server address. Check Settings and try again.";
        return;
    }
    cancel_startup();
    try {
        const UpstreamTarget target{options.target_host, options.target_port, targets.begin()->endpoint()};
        finish_start(target);
        const auto endpoint = proxy->listen_endpoint();
        const auto address = endpoint.address().to_string();
        connection_status.listen = (endpoint.address().is_v6() ? '[' + address + ']' : address) + ':' + to_string(endpoint.port());
        connection_status.state = ProxyConnectionState::Listening;
        connection_status.message = "Proxy listening. Connect Minecraft to " + connection_status.listen + '.';
    } catch (const std::exception& failure) {
        stop_proxy();
        connection_status.message = "Could not start proxy: " + string(failure.what());
    }
}

void ConnectionService::finish_start(const UpstreamTarget& target) {
    start_capture(true);
    start_agent();
    start_events();
    try {
        proxy = make_unique<ProxyServer>(context, options.listen, target, options.mode, events, keys);
    } catch (const system_error& error) {
        if (error.code() == address_in_use) {
            throw runtime_error("Local proxy port " + to_string(options.listen.port()) + " is already in use. Choose another Listen port in Settings.");
        }
        throw;
    }
    proxy->enable_history();
    start_experiments();
    on_started();
    proxy->start();
}

void ConnectionService::cancel_startup() {
    ++startup_generation;
    if (resolver) {
        resolver->cancel();
        resolver.reset();
    }
    if (startup_deadline) {
        try {
            startup_deadline->cancel();
        } catch (const system_error&) {
        }
        startup_deadline.reset();
    }
}

}
