#include "control/ExperimentRunner.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "control/FingerprintFiles.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "capture/CaptureComparison.hpp"
#include "ui/CaptureBrowser.hpp"
#include "capture/CaptureInspection.hpp"
#include "control/ConsoleInput.hpp"
#include "ui/TerminalUi.hpp"
#include "auth/MinecraftAuthenticator.hpp"
#include "auth/MinecraftSession.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyServer.hpp"
#include "transport/ProxyPolicy.hpp"
#include "transport/UpstreamTarget.hpp"
#include "transport/PlayLogMode.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "protocol/play/PlayPacketConsoleLogger.hpp"
#include <boost/asio/signal_set.hpp>
#include "agent/AgentKeyReceiver.hpp"
#include "agent/AgentKeyStore.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include "protocol/play/DifficultyPacket.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/error_code.hpp>

#include <charconv>
#include <csignal>
#include <syncstream>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <filesystem>

namespace {

using boost::asio::io_context;
using boost::asio::ip::make_address;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::authenticate_minecraft_account;
using m1tmc::get_minecraft_authentication_error_message;
using m1tmc::MinecraftSession;
using m1tmc::ProxyMode;
using m1tmc::ProxyServer;
using m1tmc::ConsoleInput;
using m1tmc::TerminalUi;
using m1tmc::FingerprintWorkspaceAccess;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::InterceptionWorkspaceAccess;
using std::unique_ptr;
using std::make_unique;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::log_play_packet_event;
using boost::asio::signal_set;
using std::osyncstream;
using m1tmc::AgentKeyReceiver;
using m1tmc::AgentKeyStore;
using m1tmc::AgentKey;
using std::cerr;
using std::cout;
using std::errc;
using std::exception;
using std::from_chars;
using std::make_shared;
using std::move;
using std::nullopt;
using std::optional;
using std::shared_ptr;
using std::string_view;
using std::string;
using std::uint16_t;
using m1tmc::requires_minecraft_authentication;
using m1tmc::UpstreamTarget;
using m1tmc::PlayLogMode;
using m1tmc::create_play_packet_capture_writer;
using m1tmc::PlayPacketCaptureWriter;
using m1tmc::PlayPacketCaptureOptions;
using m1tmc::PlayPacketCaptureError;
using m1tmc::CapturePayloadMode;
using m1tmc::CaptureState;
using std::to_string;
using std::vector;
using m1tmc::apply_capture_option;
using m1tmc::Difficulty;
using m1tmc::PlayPacketTransformConfig;
using std::filesystem::path;
using std::make_unique;
using std::unique_ptr;

optional<uint16_t> parse_port(string_view port_text) {
    unsigned int parsed_port = 0;
    const auto parse_result = from_chars(port_text.data(), port_text.data() + port_text.size(), parsed_port);

    if (parse_result.ec != errc{} || parse_result.ptr != port_text.data() + port_text.size() || parsed_port == 0 || parsed_port > 65'535) {
        return nullopt;
    }

    return static_cast<uint16_t>(parsed_port);
}

optional<ProxyMode> parse_proxy_mode(string_view mode_text) {
    if (mode_text == "relay") {
        return ProxyMode::Relay;
    }

    if (mode_text == "offline-intercept") {
        return ProxyMode::OfflineIntercept;
    }

    if (mode_text == "online-intercept") {
        return ProxyMode::OnlineIntercept;
    }

    if (mode_text == "agent-intercept") {
        return ProxyMode::AgentIntercept;
    }

    return nullopt;
}

optional<PlayLogMode> parse_play_log_mode(string_view mode_text) {
    if (mode_text == "all") {
        return PlayLogMode::All;
    }

    if (mode_text == "important") {
        return PlayLogMode::Important;
    }

    if (mode_text == "none") {
        return PlayLogMode::None;
    }

    return nullopt;
}

optional<Difficulty> parse_difficulty(string_view difficulty_text) {
    if (difficulty_text == "peaceful") {
        return Difficulty::Peaceful;
    }

    if (difficulty_text == "easy") {
        return Difficulty::Easy;
    }

    if (difficulty_text == "normal") {
        return Difficulty::Normal;
    }

    if (difficulty_text == "hard") {
        return Difficulty::Hard;
    }

    return nullopt;
}

optional<uint16_t> parse_held_item_slot(string_view slot_text) {
    unsigned int parsed_slot = 0;
    const auto parse_result = from_chars(slot_text.data(), slot_text.data() + slot_text.size(), parsed_slot);

    if (parse_result.ec != errc{} || parse_result.ptr != slot_text.data() + slot_text.size() || parsed_slot > 8) {
        return nullopt;
    }

    return static_cast<uint16_t>(parsed_slot);
}

}

int main(int argument_count, char* argument_values[]) {
    if (argument_count > 1 && (string_view(argument_values[1]) == "inspect-fingerprint" || string_view(argument_values[1]) == "compare-fingerprints")) {
        vector<string_view> arguments(argument_values + 2, argument_values + argument_count);
        return string_view(argument_values[1]) == "inspect-fingerprint" ? m1tmc::run_fingerprint_inspection(arguments, cout, cerr) : m1tmc::run_fingerprint_comparison(arguments, cout, cerr);
    }
    if (argument_count > 1 && string_view(argument_values[1]) == "inspect-mutations") {
        if (argument_count == 3 && string_view(argument_values[2]) == "--help") { cout << "Usage: m1tmc inspect-mutations <path> [case-index]\nRegenerates and verifies a saved mutation batch locally. Nothing sent.\n"; return 0; }
        if (argument_count < 3 || argument_count > 4) { cerr << "Usage: m1tmc inspect-mutations <path> [case-index]\n"; return 1; }
        const auto batch = m1tmc::load_packet_mutations(argument_values[2]);
        if (!batch) { cerr << batch.error() << '\n'; return 1; }
        if (argument_count == 3) cout << m1tmc::describe_packet_mutations(*batch);
        else {
            std::uint64_t index = 0;
            const string_view value(argument_values[3]);
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), index);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !index || index > batch->cases.size()) { cerr << "Select a positive case index from the saved batch.\n"; return 1; }
            cout << m1tmc::describe_packet_mutation_case(*batch, static_cast<std::size_t>(index));
        }
        return 0;
    }
    if (argument_count > 1 && string_view(argument_values[1]) == "script-check") {
        if (argument_count != 3) { cerr << "Usage: m1tmc script-check <path>\n"; return 1; }
        const auto script = m1tmc::load_experiment_script(argument_values[2]);
        if (!script) { cerr << script.error() << '\n'; return 1; }
        cout << "Script syntax valid: " << script->steps.size() << " steps, " << script->sends << " send/replacement steps, " << script->duration_ms << " ms maximum waits/timeouts including send spacing. Runtime values are checked when executed. Nothing sent.\n";
        return 0;
    }
    if (argument_count > 1 && string_view(argument_values[1]) == "protocol-coverage") {
        vector<string_view> arguments(argument_values + 2, argument_values + argument_count);
        return m1tmc::run_protocol_coverage(arguments, cout, cerr);
    }
    if (argument_count > 1 && string_view(argument_values[1]) == "compare-packets") {
        vector<string_view> arguments(argument_values + 2, argument_values + argument_count);
        return m1tmc::run_capture_comparison(arguments, cout, cerr);
    }
    if (argument_count > 1 && string_view(argument_values[1]) == "inspect-capture") {
        vector<string_view> arguments(argument_values + 2, argument_values + argument_count);
        const auto options = m1tmc::parse_capture_inspection_options(arguments);
        if (options && options->tui) return m1tmc::run_capture_browser(*options, cout, cerr);
        return m1tmc::run_capture_inspection(arguments, cout, cerr);
    }

    if (argument_count < 7 || string_view(argument_values[1]) != "--mode") {
        cerr << "Usage: m1tmc --mode "
             << "<relay|offline-intercept|online-intercept|agent-intercept> "
             << "[--play-log <all|important|none>] "
             << "[--capture <path>] "
             << "[--agent-socket <path>] "
             << "[--force-difficulty <peaceful|easy|normal|hard>] "
             << "[--force-held-slot <0-8>] [--console <on|off>] [--tui <on|off>] "
             << "[--capture-payload <full|metadata>] [--capture-direction <both|c2s|s2c>] "
             << "[--capture-packets <all|id,id,...>] [--capture-max-bytes <bytes; 0=unlimited, default=67108864>] "
             << "<listen-address> <listen-port> <target-address> <target-port>\n"
             << "Mutation inspection: m1tmc inspect-mutations <path> [case-index]\nScript validation: m1tmc script-check <path>\nSchema coverage: m1tmc protocol-coverage --help\nOffline inspection: m1tmc inspect-capture --help\nPacket comparison: m1tmc compare-packets --help\nSaved fingerprints: m1tmc inspect-fingerprint --help | m1tmc compare-fingerprints --help\n";
        return 1;
    }

    const auto proxy_mode = parse_proxy_mode(argument_values[2]);

    if (!proxy_mode) {
        cerr << "Mode must be relay, offline-intercept, "
             << "online-intercept or agent-intercept.\n";
        return 1;
    }

    PlayLogMode play_log_mode = PlayLogMode::All;
    PlayPacketTransformConfig play_packet_transform_config;
    optional<path> capture_path;
    PlayPacketCaptureOptions capture_options;
    bool capture_options_set = false;
    optional<path> agent_socket_path;
    bool console_enabled = false;
    bool tui_enabled = false;

    const int endpoint_argument_index = argument_count - 4;
    int option_argument_index = 3;

    while (option_argument_index < endpoint_argument_index) {
        if (option_argument_index + 1 >= endpoint_argument_index) {
            cerr << "Proxy option is missing its value.\n";
            return 1;
        }

        const string_view option = argument_values[option_argument_index];
        const string_view value = argument_values[option_argument_index + 1];

        if (option == "--play-log") {
            const auto parsed_play_log_mode = parse_play_log_mode(value);

            if (!parsed_play_log_mode) {
                cerr << "Play log mode must be all, important or none.\n";
                return 1;
            }

            play_log_mode = *parsed_play_log_mode;
        } else if (option == "--tui") {
            if (value != "on" && value != "off") {
                cerr << "TUI must be on or off.\n";
                return 1;
            }
            tui_enabled = value == "on";
        } else if (option == "--console") {
            if (value != "on" && value != "off") {
                cerr << "Console must be on or off.\n";
                return 1;
            }
            console_enabled = value == "on";
        } else if (option == "--capture") {
            capture_path = path(value);
        } else if (option.starts_with("--capture-")) {
            const auto parsed = apply_capture_option(capture_options, option, value);
            if (!parsed) {
                cerr << parsed.error() << '\n';
                return 1;
            }
            capture_options_set = true;
        } else if (option == "--agent-socket") {
            agent_socket_path = path(value);
        } else if (option == "--force-difficulty") {
            const auto difficulty = parse_difficulty(value);

            if (!difficulty) {
                cerr << "Forced difficulty must be peaceful, easy, normal or hard.\n";
                return 1;
            }

            play_packet_transform_config.forced_difficulty = *difficulty;
        } else if (option == "--force-held-slot") {
            const auto slot = parse_held_item_slot(value);

            if (!slot) {
                cerr << "Forced held item slot must be an integer between 0 and 8.\n";
                return 1;
            }

            play_packet_transform_config.forced_held_item_slot = *slot;
        } else {
            cerr << "Unknown option: " << option << '\n';
            return 1;
        }

        option_argument_index += 2;
    }

    if (*proxy_mode == ProxyMode::AgentIntercept && !agent_socket_path) {
        cerr << "Agent interception requires --agent-socket.\n";
        return 1;
    }

    if (capture_options_set && !capture_path) {
        cerr << "Capture options require --capture <path>.\n";
        return 1;
    }

    if (tui_enabled && console_enabled) {
        cerr << "Use either --tui on or --console on.\n";
        return 1;
    }
    if (tui_enabled && !TerminalUi::supported()) {
        cerr << "TUI requires an interactive terminal with TERM set (not dumb).\n";
        return 1;
    }
    if (tui_enabled) play_log_mode = PlayLogMode::None;

    if ((console_enabled || tui_enabled) && *proxy_mode != ProxyMode::AgentIntercept) {
        cerr << "Console and TUI require agent-intercept mode.\n";
        return 1;
    }

    const char* listen_address_text = argument_values[endpoint_argument_index];
    const char* listen_port_text = argument_values[endpoint_argument_index + 1];
    const char* target_address_text = argument_values[endpoint_argument_index + 2];
    const char* target_port_text = argument_values[endpoint_argument_index + 3];

    const auto listen_port = parse_port(listen_port_text);
    const auto target_port = parse_port(target_port_text);

    if (!listen_port || !target_port) {
        cerr << "Ports must be integers between 1 and 65535.\n";
        return 1;
    }

    error_code listen_address_error;
    const auto listen_address = make_address(listen_address_text, listen_address_error);

    if (listen_address_error) {
        cerr << "Listen address must be a valid IP address.\n";
        return 1;
    }

    try {
        io_context input_output_context;
        tcp::resolver target_resolver(input_output_context);
        error_code target_resolution_error;
        const auto resolved_targets = target_resolver.resolve(target_address_text, target_port_text, target_resolution_error);

        if (target_resolution_error || resolved_targets.empty()) {
            cerr << "Could not resolve target host " << target_address_text << ':' << *target_port << ".\n";
            return 1;
        }

        const tcp::endpoint target_endpoint = resolved_targets.begin()->endpoint();
        const UpstreamTarget upstream_target{target_address_text, *target_port, target_endpoint};
        
        shared_ptr<const MinecraftSession> minecraft_session;

        if (requires_minecraft_authentication(*proxy_mode)) {
            const char* microsoft_client_identifier = std::getenv("M1TMC_MICROSOFT_CLIENT_ID");

            if (microsoft_client_identifier == nullptr || *microsoft_client_identifier == '\0') {
                cerr << "M1TMC_MICROSOFT_CLIENT_ID is not set.\n";
                return 1;
            }

            auto authentication_result = authenticate_minecraft_account(microsoft_client_identifier);

            if (!authentication_result) {
                cerr << "Minecraft authentication failed: " << get_minecraft_authentication_error_message(authentication_result.error()) << '\n';
                return 1;
            }

            cout << "Authenticated as " << authentication_result->profile_name << ".\n";
            minecraft_session = make_shared<const MinecraftSession>(move(*authentication_result));
        }
        shared_ptr<PlayPacketCaptureWriter> play_packet_capture_writer;

        if (capture_path) {
            auto capture_writer_result = create_play_packet_capture_writer(*capture_path, capture_options);

            if (!capture_writer_result) {
                cerr << "Could not open Play packet capture file: " << capture_path->string() << '\n';
                return 1;
            }

            play_packet_capture_writer = move(*capture_writer_result);
            cout << "Capturing Play packets to " << capture_path->string() << ".\n";
            cout << "Capture schema 3, payload=" << (capture_options.payload_mode == CapturePayloadMode::Full ? "full" : "metadata") << ", max bytes=" << capture_options.maximum_bytes << " (0=unlimited).\n";
        }

        shared_ptr<AgentKeyStore> agent_key_store;
        unique_ptr<AgentKeyReceiver> agent_key_receiver;

        if (agent_socket_path) {
            agent_key_store = make_shared<AgentKeyStore>();

            agent_key_receiver = make_unique<AgentKeyReceiver>(input_output_context, *agent_socket_path, [agent_key_store](AgentKey key) {
                const auto process_identifier = key.process_identifier;
                const bool accepted = agent_key_store->store(move(key));
                if (accepted) {
                    osyncstream(cout) << "Registered Minecraft login secret from JVM PID " << process_identifier << ".\n";
                } else {
                    osyncstream(cout) << "Rejected duplicate or excess agent login secret from JVM PID " << process_identifier << ".\n";
                }
                return accepted;
            });

            agent_key_receiver->start();
            cout << "Listening for Minecraft AES secret on " << agent_socket_path->string() << ".\n";
        }

        unique_ptr<TerminalUi> tui;
        auto play_event_dispatcher = make_shared<PlayPacketEventDispatcher>([play_log_mode, capture_writer = play_packet_capture_writer](const PlayPacketEvent& event) mutable {
            if (event.dropped_events_before != 0) {
                osyncstream(cout) << "Event output queue overflow: " << event.dropped_events_before << " packet events were lost.\n";
            }
            log_play_packet_event(event, play_log_mode);
            if (capture_writer) {
                const auto written = capture_writer->write(event);
                if (!written) {
                    osyncstream(cout) << (written.error() == PlayPacketCaptureError::SizeLimitReached ? "Capture size limit reached; file capture stopped. Proxy and console remain active.\n" : "Play packet capture failed; file capture has been disabled.\n");
                    capture_writer.reset();
                }
            }
        });

        signal_set shutdown_signals(input_output_context, SIGINT, SIGTERM);
        shutdown_signals.async_wait([&input_output_context](const error_code& error, int) {
            if (!error) {
                input_output_context.stop();
            }
        });

        ProxyServer proxy_server(
          input_output_context,
          tcp::endpoint(listen_address, *listen_port),
          upstream_target,
          *proxy_mode,
          play_packet_transform_config,
          move(minecraft_session),
          play_event_dispatcher,
          move(agent_key_store)
        );
        proxy_server.start();
        unique_ptr<m1tmc::ExperimentRunner> experiment;
        unique_ptr<ConsoleInput> console;
        auto script_trace = make_shared<std::vector<string>>();
        if (console_enabled || tui_enabled) {
            proxy_server.enable_history();
            experiment = make_unique<m1tmc::ExperimentRunner>(input_output_context, [&proxy_server](auto session, const auto& packet, auto direction) { return proxy_server.script_send(session, packet, direction); }, [script_trace](const string& line) { if (script_trace->size() == 128) script_trace->erase(script_trace->begin()); script_trace->push_back(line.substr(0, 1024)); osyncstream(cout) << line << '\n'; }, [&proxy_server](auto session, const auto& packet, auto direction, auto timeout, auto completion) { return proxy_server.script_replace(session, packet, direction, timeout, std::move(completion)); }, [&proxy_server](auto session) { proxy_server.cancel_script_replacement(session); });
            proxy_server.set_packet_observer(experiment->observer());
        }
        if (console_enabled) {
            console = make_unique<ConsoleInput>(input_output_context, [&proxy_server, &experiment](const string& command) {
                const auto result = experiment->command(command);
                osyncstream(cout) << (result ? *result : proxy_server.execute_command(command)) << '\n';
            });
            console->start();
            osyncstream(cout) << "Console enabled. Type help, sessions or script-help.\n";
        }
        if (tui_enabled) {
            proxy_server.enable_history();
            m1tmc::ScriptWorkspaceAccess scripts;
            scripts.directory = m1tmc::default_script_directory();
            scripts.check = [](std::string_view source) {
                const auto checked = m1tmc::parse_experiment_script(source);
                return checked ? string("Syntax valid; runtime values checked during execution. Nothing sent.") : checked.error();
            };
            scripts.run = [&experiment](auto session, std::string_view source) { return experiment->run(session, source); };
            scripts.stop = [&experiment] { return *experiment->command("script-stop"); };
            scripts.status = [&experiment] { return *experiment->command("script-status"); };
            scripts.trace = [script_trace] { return *script_trace; };
            InterceptionWorkspaceAccess interception;
            interception.snapshot = [&proxy_server](auto number) { return proxy_server.interception_snapshot(number); };
            interception.command = [&proxy_server](auto number, const auto& command) { return proxy_server.interception_command(number, command); };
            DraftWorkspaceAccess drafts;
            drafts.snapshot = [&proxy_server](auto number) { return proxy_server.draft_snapshot(number); };
            drafts.create = [&proxy_server](auto number, const auto& entry) { return proxy_server.create_draft(number, entry); };
            drafts.command = [&proxy_server](auto number, const auto& command) { return proxy_server.draft_command(number, command); };
            auto status = [play_packet_capture_writer, play_event_dispatcher, capture_path, target = string(target_address_text), port = *target_port] {
                vector<string> lines;
                if (!play_packet_capture_writer) lines.push_back("Capture: off | output drops " + to_string(play_event_dispatcher->dropped_events()));
                else {
                    const auto capture = play_packet_capture_writer->status();
                    const string state = capture.state == CaptureState::Active ? "active" : capture.state == CaptureState::LimitReached ? "stopped (size limit)" : "FAILED";
                    lines.push_back("Capture: " + state + " | " + to_string(capture.bytes) + "/" + (capture.options.maximum_bytes == 0 ? "unlimited" : to_string(capture.options.maximum_bytes)) + " bytes");
                    lines.push_back("File: " + capture_path->string());
                    lines.push_back("Records: " + to_string(capture.records) + " | filtered events: " + to_string(capture.filtered));
                    lines.push_back("Payload: " + string(capture.options.payload_mode == CapturePayloadMode::Full ? "full" : "metadata") + " | direction: " + (!capture.options.direction ? "both" : *capture.options.direction == m1tmc::PacketDirection::ClientToServer ? "c2s" : "s2c"));
                    string identifiers = "Packet IDs: ";
                    if (capture.options.packet_ids.empty()) identifiers += "all";
                    else for (const auto id : capture.options.packet_ids) {
                        if (identifiers.size() > 160) { identifiers += " ..."; break; }
                        identifiers += to_string(id) + " ";
                    }
                    lines.push_back(identifiers);
                    lines.push_back("Byte/record counters cover complete records accepted by the stream, possibly buffered.");
                }
                lines.push_back("Output events dropped: " + to_string(play_event_dispatcher->dropped_events()) + " | sink failures: " + to_string(play_event_dispatcher->sink_failures()));
                lines.push_back("Target: " + target + ":" + to_string(port));
                return lines;
            };
            const auto mutation_script_directory = scripts.directory;
            tui = make_unique<TerminalUi>(input_output_context, [&proxy_server] { return proxy_server.session_snapshots(); }, [&proxy_server](auto number, const auto& filter) { return proxy_server.history_snapshot(number, filter); }, move(drafts), move(status), move(interception), move(scripts));
            tui->set_mutation_workspace({[&proxy_server](auto number, auto draft, const auto& recipe) { return proxy_server.generate_mutations(number, draft, recipe); }, [&proxy_server](auto number, std::string_view batch, auto index) { return proxy_server.stage_mutation(number, batch, index); }}, mutation_script_directory);
            m1tmc::EntityWorkspaceAccess entities;
            entities.snapshot = [&proxy_server](auto number, std::string_view filter, bool include_closed) { return proxy_server.entity_snapshot(number, filter, include_closed); };
            entities.history = [&proxy_server](auto number, std::int32_t id, std::uint64_t generation) { return proxy_server.entity_history_snapshot(number, id, generation); };
            entities.packet = [&proxy_server](auto number, std::uint64_t sequence) { return proxy_server.packet_snapshot(number, sequence); };
            tui->set_entity_workspace(move(entities));
            tui->set_fingerprint_workspace(FingerprintWorkspaceAccess{[&proxy_server] { return proxy_server.fingerprint_snapshot(); }, string(target_address_text) + ':' + to_string(*target_port)});
            tui->start();
        }
        input_output_context.run();
        proxy_server.stop();
        play_event_dispatcher->close();
        if (tui) {
            tui->stop();
            osyncstream(cout) << "TUI closed. Proxy stopped.\n";
        }
        if (play_packet_capture_writer && !play_packet_capture_writer->flush()) {
            osyncstream(cout) << "Play packet capture flush failed; the capture may be incomplete.\n";
        }
        if (play_event_dispatcher->dropped_events() != 0 || play_event_dispatcher->sink_failures() != 0) {
            osyncstream(cout) << "Event output summary: " << play_event_dispatcher->dropped_events() << " dropped, " << play_event_dispatcher->sink_failures() << " sink failures.\n";
        }
    } catch (const exception& exception) {
        cerr << "m1tmc could not start: " << exception.what() << '\n';
        return 1;
    }

    return 0;
}
