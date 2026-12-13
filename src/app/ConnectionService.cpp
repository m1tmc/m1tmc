// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"

#include "ui/localization/Localization.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <iostream>
#include <stdexcept>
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
using std::optional;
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

ConnectionService::ConnectionService(ProxyOptions initial) : options(std::move(initial)) {
}

ConnectionService::~ConnectionService() {
    context.stop();
    stop_proxy();
}

void ConnectionService::set_packet_observer(ProxyServer::PacketObserver observer) {
    packet_observer = std::move(observer);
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
            return unexpected("Choose a new capture file path. Existing captures will not be overwritten.");
        }
    }

    parsed->script_path = options.script_path;
    parsed->access_path = options.access_path;
    if (log) {
        parsed->play_log = *log;
    }

    options = std::move(*parsed);
    const auto agent_socket = options.agent_socket ? options.agent_socket->u8string() : std::u8string{};
    connection_status = {
        .state = ProxyConnectionState::Starting,
        .server = connection_address(options.target_host, options.target_port),
        .listen = connection_address(options.listen.address().to_string(), options.listen.port()),
        .message = "Resolving server address...",
        .mode = settings.mode,
        .agent_socket = string(agent_socket.begin(), agent_socket.end()),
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

        throw runtime_error("Local port " + to_string(options.listen.port()) + " is already in use. Change the local port in Advanced settings.");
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

void ConnectionService::prepare_listener(const UpstreamTarget& target, bool exclusive_capture) {
    start_capture(exclusive_capture);
    start_agent();
    start_events();

    try {
        proxy = make_unique<ProxyServer>(context, options.listen, target, options.mode, observations->dispatcher(), keys);
    } catch (const system_error& failure) {
        if (failure.code() != address_in_use || !options.automatic_listen_port || !options.listen.address().is_loopback()) {
            throw;
        }

        const tcp::endpoint available_port{options.listen.address(), 0};
        proxy = make_unique<ProxyServer>(context, available_port, target, options.mode, observations->dispatcher(), keys);
    }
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
            const bool accepted = store->store(std::move(key));
            key.clear_secret();
            schedule_agent_key_expiry(store, deadline);

            if (accepted) {
                SynchronizedOutput(cout) << "[INFO] [Agent] Registered Minecraft login secret from JVM PID " << process_identifier << ".\n";
            } else {
                SynchronizedOutput(cout) << "[WARN] [Agent] Rejected conflicting, invalid or excess agent login secret from JVM PID " << process_identifier << ".\n";
            }

            return accepted;
        });

        agent->set_input_handler([this](const AgentInput& input) { return handle_agent_input(input); });
        agent->set_input_status_handler([this](const AgentInputStatus& status) { return handle_agent_input_status(status); });
        agent->start();
    } catch (const std::exception& failure) {
        throw runtime_error("Java-agent socket '" + options.agent_socket->string() + "': " + failure.what());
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

    if (observations) {
        retained_pick = world_pick_snapshot();
    }

    ConnectionObservations::Outputs outputs{
        .log = options.play_log,
        .capture = capture,
        .packets = std::move(javascript_sink),
        .sessions = std::move(javascript_sessions),
        .loss = std::move(javascript_loss),
        .poll = javascript_reporter
    };
    if (entity_references) {
        outputs.entity_release = [this](const WorldBlockObservation& observed) { prepare_entity_references(observed); };
    }

    observations = make_unique<ConnectionObservations>(context, std::move(outputs));
    configure_block_observer();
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

void ConnectionService::fail_startup(std::string_view message, std::string_view detail) {
    stop_proxy();
    connection_status.message.assign(message);
    connection_status.message.append(detail);
    SynchronizedOutput(cout) << "[ERROR] [Listener] " << connection_status.message << '\n';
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

    string summary;
    if (agent) {
        try {
            agent->stop();
        } catch (const std::exception& failure) {
            summary = "Agent socket cleanup failed: " + string(failure.what());
            SynchronizedOutput(cout) << "[ERROR] [Agent] " << summary << '\n';
        }
        agent.reset();
    }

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

    if (capture && !capture->flush()) {
        SynchronizedOutput(cout) << "[ERROR] [Capture] Play packet capture flush failed; the capture may be incomplete.\n";
        if (!summary.empty()) {
            summary += ' ';
        }
        summary += "Capture flush failed; the capture may be incomplete.";
    }

    const auto drops = ending_observations ? observations->dropped_events() : 0;
    const auto failures = ending_observations ? observations->sink_failures() : 0;

    if (drops || failures) {
        SynchronizedOutput(cout) << "[WARN] [Output] Event output summary: " << drops << " dropped, " << failures << " sink failures.\n";
        summary += " Output events dropped: " + to_string(drops) + "; sink failures: " + to_string(failures) + '.';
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
        SynchronizedOutput(cout) << "[INFO] [Listener] Local listener stopped.\n";
    }

    proxy.reset();
    agent_key_deadline.reset();
    keys.reset();
    capture.reset();

    connection_status = {};
    connection_status.message = summary.empty() ? "Proxy stopped." : std::move(summary);
    on_stopped();
}

expected<void, string> ConnectionService::set_network_delay(const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) {
    return proxy ? proxy->set_network_delay(binding, c2s, s2c, std::move(valid)) : unexpected("Proxy stopped.");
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

FingerprintSnapshot ConnectionService::fingerprint_snapshot() const {
    return proxy ? proxy->fingerprint_snapshot() : FingerprintSnapshot{};
}

uint64_t ConnectionService::next_session_number() const {
    return proxy ? proxy->next_session_number() : 0;
}

vector<string> ConnectionService::status_lines() const {
    vector<string> lines;

    for (const auto& line : status_report()) {
        lines.push_back(line.text);
    }

    return lines;
}

vector<ConnectionStatusLine> ConnectionService::status_report() const {
    vector<ConnectionStatusLine> lines;

#ifdef M1TMC_HAS_JAVASCRIPT
    if (javascript) {
        const auto script = javascript->snapshot();
        lines.push_back({(script.accepting_events ? community_messages().text("tui.connectionservice.javascript_observing_processed_dropped_log_drops", {{"script_processed_packets", to_string(script.processed_packets)}, {"script_dropped_packets", to_string(script.dropped_packets)}, {"script_dropped_messages", to_string(script.dropped_messages)}}) : community_messages().text("tui.connectionservice.javascript_stopped_processed_dropped_log_drops", {{"script_processed_packets", to_string(script.processed_packets)}, {"script_dropped_packets", to_string(script.dropped_packets)}, {"script_dropped_messages", to_string(script.dropped_messages)}}))});
        lines.push_back({community_messages().text("tui.connectionservice.javascript_sources_files_bytes_pending_timers", {{"script_loaded_source_files", to_string(script.loaded_source_files)}, {"script_loaded_source_bytes", to_string(script.loaded_source_bytes)}, {"script_pending_timers", to_string(script.pending_timers)}}), true});
    }
#endif

    if (!capture) {
        lines.push_back({community_messages().text("tui.connectionservice.capture_off_output_drops", {{"state", to_string(observations ? observations->dropped_events() : 0)}})});
    } else {
        const auto status = capture->status();
        string state;

        switch (status.state) {
            case CaptureState::Active:
                state = community_messages().text("tui.connectionservice.active");
                break;
            case CaptureState::LimitReached:
                state = community_messages().text("tui.connectionservice.stopped_size_limit");
                break;
            case CaptureState::Failed:
                state = community_messages().text("tui.connectionservice.failed");
                break;
        }

        const auto limit = status.options.maximum_bytes ? to_string(status.options.maximum_bytes) : community_messages().text("tui.connectionservice.unlimited");
        lines.push_back({community_messages().text("tui.connectionservice.capture_bytes", {{"state", state}, {"status_bytes", to_string(status.bytes)}, {"limit", limit}}), false, status.state == CaptureState::Failed});
        lines.push_back({community_messages().text("tui.connectionservice.file", {{"capture_path_string", options.capture_path->string()}}), true});
        lines.push_back({community_messages().text("tui.connectionservice.records_filtered_events", {{"status_records", to_string(status.records)}, {"status_filtered", to_string(status.filtered)}}), true});

        const auto payload = status.options.payload_mode == CapturePayloadMode::Full ? "full" : "metadata";
        string direction = "both";
        if (status.options.direction) {
            direction = *status.options.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        }

        lines.push_back({community_messages().text("tui.connectionservice.payload_direction", {{"payload", string(payload)}, {"direction", direction}}), true});

        string identifiers = community_messages().text("tui.connectionservice.packet_ids");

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

        lines.push_back({std::move(identifiers), true});
        lines.push_back({community_messages().text("tui.connectionservice.byte_record_counters_cover_complete_records_accepted_by_the"), true});
    }

    const auto progress = observations ? observations->progress() : PlayPacketDispatchProgress{};
    for (const auto& session : session_snapshots()) {
        const auto status = world_input_status(session.number);
        if (!status.diagnostic.empty()) {
            lines.push_back({community_messages().text("tui.connectionservice.connection", {{"session_identity", session.identity}, {"status_diagnostic", status.diagnostic}})});
        }
        if (auto reference = entity_reference_status(session.number); !reference.empty()) {
            lines.push_back({std::move(reference)});
        }
    }

    lines.push_back({community_messages().text("tui.connectionservice.world_observation_accepted_completed_last_sequence_queued_bytes", {{"progress_accepted", to_string(progress.accepted)}, {"progress_completed", to_string(progress.completed)}, {"progress_last_sequence", to_string(progress.last_sequence)}, {"progress_queued_events", to_string(progress.queued_events)}, {"progress_queued_bytes", to_string(progress.queued_bytes)}})});
    lines.push_back({community_messages().text("tui.connectionservice.output_events_dropped_sink_failures", {{"state", to_string(observations ? observations->dropped_events() : 0)}, {"state_2", to_string(observations ? observations->sink_failures() : 0)}}), !observations || (observations->dropped_events() == 0 && observations->sink_failures() == 0)});

    if (proxy) {
        for (const auto& failure : proxy->network_delay_errors()) {
            lines.push_back({failure});
        }
    }

    if (proxy || connection_status.state == ProxyConnectionState::Starting) {
        lines.push_back({community_messages().text("tui.connectionservice.server_address", {{"options_target_port", connection_address(options.target_host, options.target_port)}})});
    }
    lines.push_back({(options.play_log == PlayLogMode::All ? community_messages().text("tui.connectionservice.packet_logs_all_packets") : (options.play_log == PlayLogMode::Important ? community_messages().text("tui.connectionservice.packet_logs_important_packets") : community_messages().text("tui.connectionservice.packet_logs_no_packet_logs")))});
    lines.push_back({community_messages().text("tui.connectionservice.output_queue_pending_chunk_observations", {{"state", to_string(observations ? observations->pending_chunks() : 0)}}), true});

    if (campaign) {
        const auto current = campaign->snapshot();

        if (current.run_id) {
            lines.push_back({community_messages().text("tui.connectionservice.campaign_session", {{"current_status", string(packet_campaign_status_name(current.status))}, {"current_session", to_string(current.session)}})});
        } else {
            lines.push_back({community_messages().text("tui.connectionservice.campaign_idle")});
        }
        if (!current.message.empty()) {
            lines.push_back({current.message});
        }
    }

    return lines;
}

}
