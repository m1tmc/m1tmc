#include "app/ProxyApplication.hpp"
#include "app/PacketLogging.hpp"

#include <boost/system/system_error.hpp>

#include <csignal>
#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::ip::tcp;
using boost::asio::steady_timer;
using boost::system::error_code;
using boost::system::system_error;
using std::cout;
using std::expected;
using std::int32_t;
using std::size_t;
using std::filesystem::path;
using std::make_shared;
using std::make_unique;
using std::move;
using std::osyncstream;
using std::optional;
using std::runtime_error;
using std::shared_ptr;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_CAPTURE_FILTER_DISPLAY_CHARACTERS = 160;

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

ProxyApplication::ProxyApplication(ProxyOptions options) : options(move(options)), signals(context, SIGINT, SIGTERM) {}

ProxyApplication::~ProxyApplication() {
    shutdown();
}

UpstreamTarget ProxyApplication::resolve_target() {
    tcp::resolver resolver(context);
    error_code error;
    const auto targets = resolver.resolve(options.target_host, to_string(options.target_port), error);
    if (error || targets.empty()) {
        throw runtime_error("Could not resolve target host " + options.target_host + ':' + to_string(options.target_port) + '.');
    }
    return {options.target_host, options.target_port, targets.begin()->endpoint()};
}

void ProxyApplication::run() {
    if (options.tui && !TerminalUi::supported()) {
        throw runtime_error("TUI requires an interactive terminal with TERM set (not dumb).");
    }
    const auto target = resolve_target();
    start_capture();
    start_agent();
    start_events();
    proxy = make_unique<ProxyServer>(context, options.listen, target, options.mode, events, keys);
    if (options.tui) {
        start_ui();
    }
    signals.async_wait([this](const error_code& error, int) {
        if (!error) {
            context.stop();
        }
    });
    proxy->start();
    context.run();
    shutdown();
}

void ProxyApplication::start_capture() {
    if (!options.capture_path) {
        return;
    }
    const auto opened = create_play_packet_capture_writer(*options.capture_path, options.capture);
    if (!opened) {
        throw runtime_error("Could not open Play packet capture file: " + options.capture_path->string());
    }
    capture = *opened;
    const auto payload = options.capture.payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
    cout << "Capturing Play packets to " << options.capture_path->string() << ".\n";
    cout << "Capture schema 3, payload=" << payload << ", max bytes=" << options.capture.maximum_bytes << " (0=unlimited).\n";
}

void ProxyApplication::start_agent() {
    if (!options.agent_socket) {
        return;
    }
    keys = make_shared<AgentKeyStore>();
    agent_key_deadline = make_shared<steady_timer>(context);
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
}

void ProxyApplication::start_events() {
    events = make_shared<PlayPacketEventDispatcher>([log = options.play_log, writer = capture](const PlayPacketEvent& event) mutable {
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
    });
}

void ProxyApplication::start_experiments() {
    ProxyServer* server = proxy.get();
    const auto send_packet = [server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) {
        return server->script_send(session, packet, direction);
    };
    const auto record_trace = [this](const string& line) {
        if (script_trace.size() == MAXIMUM_SCRIPT_TRACE_LINES) {
            script_trace.erase(script_trace.begin());
        }
        script_trace.push_back(line.substr(0, MAXIMUM_SCRIPT_TRACE_CHARACTERS));
        osyncstream(cout) << line << '\n';
    };
    const auto replace_packet = [server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t timeout, ReplacementCompletion completion) {
        return server->script_replace(session, packet, direction, timeout, move(completion));
    };
    const auto cancel_replacement = [server](uint64_t session) {
        server->cancel_script_replacement(session);
    };
    experiment = make_unique<ExperimentRunner>(context, send_packet, record_trace, replace_packet, cancel_replacement);
    const auto send_case = [server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t source_sequence) {
        return server->script_send(session, packet, direction, source_sequence);
    };
    const auto read_session = [server](uint64_t number) -> optional<SessionSnapshot> {
        for (const auto& session : server->session_snapshots()) {
            if (session.number == number) {
                return session;
            }
        }
        return {};
    };
    campaign = make_unique<PacketCampaignRunner>(context, send_case, read_session);
    proxy->set_packet_observer([script = experiment->observer(), cases = campaign->observer()](uint64_t number, const PlayPacketEvent& event) {
        script(number, event);
        cases(number, event);
    });
    proxy->set_session_closed_observer([script = experiment->closed_observer(), cases = campaign->closed_observer()](uint64_t number) {
        script(number);
        cases(number);
    });
}

ScriptWorkspaceAccess ProxyApplication::script_workspace() {
    ScriptWorkspaceAccess scripts;
    scripts.directory = default_script_directory();
    scripts.check = [](string_view source) {
        const auto parsed = parse_experiment_script(source);
        if (!parsed) {
            return parsed.error();
        }
        return string("Syntax valid; runtime values checked during execution. Nothing sent.");
    };
    scripts.run = [this](uint64_t number, string_view source) {
        if (!proxy || !experiment) {
            return string("Start the proxy before running a script.");
        }
        for (const auto& session : proxy->session_snapshots()) {
            if (session.number == number) {
                if (!session.ready || !session.protocol) {
                    return string("Script execution requires a ready session with a supported protocol.");
                }
                return experiment->run(number, *session.protocol, source);
            }
        }
        return string("Session is no longer active.");
    };
    scripts.stop = [this] {
        if (!experiment) {
            return string("No script is running.");
        }
        return experiment->stop();
    };
    scripts.status = [this] {
        if (!experiment) {
            return string("Proxy stopped.");
        }
        return experiment->status();
    };
    scripts.trace = [this] {
        return script_trace;
    };
    return scripts;
}

DraftWorkspaceAccess ProxyApplication::draft_workspace() {
    DraftWorkspaceAccess drafts;
    drafts.snapshot = [this](uint64_t number) {
        if (!proxy) {
            return DraftWorkspaceSnapshot{};
        }
        return proxy->draft_snapshot(number);
    };
    drafts.create = [this](uint64_t number, const PacketHistoryEntry& entry) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->create_draft(number, entry);
    };
    drafts.change = [this](uint64_t number, const DraftCommand& command) -> expected<void, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->change_draft(number, command);
    };
    drafts.send = [this](uint64_t number, uint64_t id) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->send_draft(number, id);
    };
    return drafts;
}

InterceptionWorkspaceAccess ProxyApplication::interception_workspace() {
    InterceptionWorkspaceAccess interception;
    interception.snapshot = [this](uint64_t session) {
        if (!proxy) {
            return InterceptionSnapshot{};
        }
        return proxy->interception_snapshot(session);
    };
    interception.command = [this](uint64_t session, const InterceptionCommand& command) {
        if (!proxy) {
            return string("Proxy stopped.");
        }
        return proxy->interception_command(session, command);
    };
    return interception;
}

void ProxyApplication::configure_research_workspaces(const path& script_directory) {
    EntityWorkspaceAccess entities;
    entities.aliases_file = default_entity_aliases_path();
    entities.server = [this](uint64_t number) {
        return proxy ? proxy->entity_alias_server(number) : std::nullopt;
    };
    entities.snapshot = [this](uint64_t number, string_view filter, bool include_removed) {
        if (!proxy) {
            return EntitySnapshot{};
        }
        return proxy->entity_snapshot(number, filter, include_removed);
    };
    entities.history = [this](uint64_t number, int32_t id, uint64_t generation) {
        if (!proxy) {
            return EntityHistorySnapshot{};
        }
        return proxy->entity_history_snapshot(number, id, generation);
    };
    entities.packet = [this](uint64_t number, uint64_t sequence) -> expected<PacketHistoryEntry, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->packet_snapshot(number, sequence);
    };
    tui->set_entity_workspace(move(entities));
    FingerprintWorkspaceAccess fingerprints;
    fingerprints.snapshot = [this] {
        if (!proxy) {
            return FingerprintSnapshot{};
        }
        return proxy->fingerprint_snapshot();
    };
    fingerprints.target = options.target_host + ':' + to_string(options.target_port);
    tui->set_fingerprint_workspace(move(fingerprints));
    MutationWorkspaceAccess mutations;
    mutations.generate = [this](uint64_t number, uint64_t draft, const PacketMutationRecipe& recipe) -> expected<PacketMutationBatch, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->generate_mutations(number, draft, recipe);
    };
    mutations.stage = [this](uint64_t number, string_view batch, size_t index) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->stage_mutation(number, batch, index);
    };
    mutations.run = [this](uint64_t number, string_view batch_id, const PacketCampaignOptions& options) -> expected<void, string> {
        if (!proxy || !campaign) {
            return unexpected("Start the proxy before running a campaign.");
        }
        const auto batch = proxy->mutation_snapshot(number, batch_id);
        if (!batch) {
            return unexpected(batch.error());
        }
        return campaign->start(number, *batch, options);
    };
    mutations.stop = [this](uint64_t number) {
        if (!campaign || campaign->snapshot().session != number) {
            return string("No campaign is running for this session.");
        }
        return campaign->stop();
    };
    mutations.campaign = [this] {
        if (!campaign) {
            return PacketCampaignSnapshot{};
        }
        return campaign->snapshot();
    };
    tui->set_mutation_workspace(move(mutations), script_directory);
}

void ProxyApplication::start_ui(ProxyConnectionAccess connection) {
    if (proxy) {
        proxy->enable_history();
        start_experiments();
    }
    auto scripts = script_workspace();
    const auto script_directory = scripts.directory;
    auto drafts = draft_workspace();
    auto interception = interception_workspace();
    const auto read_sessions = [this] {
        if (!proxy) {
            return vector<SessionSnapshot>{};
        }
        return proxy->session_snapshots();
    };
    const auto read_history = [this](uint64_t session, const PacketHistoryFilter& filter) {
        if (!proxy) {
            return PacketHistorySnapshot{};
        }
        return proxy->history_snapshot(session, filter);
    };
    const auto read_status = [this] {
        return status_lines();
    };
    tui = make_unique<TerminalUi>(context, read_sessions, read_history, move(drafts), read_status, move(interception), move(scripts), move(connection));
    configure_research_workspaces(script_directory);
    tui->start();
}

vector<string> ProxyApplication::status_lines() const {
    vector<string> lines;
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

void ProxyApplication::stop_proxy() {
    string summary;
    cancel_startup();
    if (experiment) {
        experiment->stop();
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
    }
    if (capture && !capture->flush()) {
        osyncstream(cout) << "Play packet capture flush failed; the capture may be incomplete.\n";
        summary = "Capture flush failed; the capture may be incomplete.";
    }
    if (events && (events->dropped_events() || events->sink_failures())) {
        osyncstream(cout) << "Event output summary: " << events->dropped_events() << " dropped, " << events->sink_failures() << " sink failures.\n";
        summary += " Output events dropped: " + to_string(events->dropped_events()) + "; sink failures: " + to_string(events->sink_failures()) + '.';
    }
    campaign.reset();
    experiment.reset();
    proxy.reset();
    agent.reset();
    agent_key_deadline.reset();
    keys.reset();
    events.reset();
    capture.reset();
    script_trace.clear();
    connection_status = {};
    connection_status.message = move(summary);
    if (tui) {
        tui->reset_workspaces();
    }
}

void ProxyApplication::shutdown() {
    if (stopped) {
        return;
    }
    stopped = true;
    context.stop();
    if (tui) {
        tui->stop();
    }
    stop_proxy();
    if (tui) {
        osyncstream(cout) << "TUI closed. Proxy stopped.\n";
    }
}

}
