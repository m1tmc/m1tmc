// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include "capture/CaptureProfile.hpp"
#include "control/ProgramEvents.hpp"
#include "control/ProgramFlow.hpp"
#include "ui/localization/Localization.hpp"
#include "platform/SynchronizedOutput.hpp"
#include "platform/Files.hpp"

#include <algorithm>
#include <csignal>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace m1tmc {

using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::make_unique;
using std::runtime_error;
using std::string;
using std::to_string;
using std::uint64_t;
using std::vector;
using std::filesystem::path;

ProxyApplication::ProxyApplication(ProxyOptions options) : ConnectionService(std::move(options)), signals(context, SIGINT, SIGTERM) {
    enable_entity_reference_preparation();

    signals.async_wait([this](const error_code& error, int) {
        if (!error) {
            context.stop();
        }
    });
}

ProxyApplication::~ProxyApplication() {
    shutdown();
}

void ProxyApplication::run() {
    if (options.tui && !TerminalUi::supported()) {
        throw runtime_error(community_messages().text("tui.proxyapplication.tui_requires_an_interactive_terminal_with_term_set_not"));
    }

    const auto target = resolve_target();
    prepare_listener(target);

    if (options.tui) {
        start_ui();
    }

    if (options.program_path) {
        proxy->enable_history();
        initialize_runners();
        run_program();
    }

    proxy->start();
    context.run();

    shutdown();
}

void ProxyApplication::run_program(std::span<const std::string_view> recordings) {
    if (const auto format = check_script_format({}, options.program_path->extension().string()); !format) {
        throw runtime_error(format.error());
    }

    auto source = read_bounded_file(*options.program_path, MAXIMUM_PROGRAM_BYTES);

    if (!source) {
        throw runtime_error(source.error());
    }

    program = std::move(*source);
    const auto parsed = parse_program(program);

    if (!parsed) {
        throw runtime_error(parsed.error());
    }

    if (options.inputs_path) {
        const auto input = read_bounded_file(*options.inputs_path, MAXIMUM_SCRIPT_INPUT_BYTES);

        if (!input) {
            throw runtime_error(input.error());
        }

        auto values = parse_program_inputs(*input);

        if (!values) {
            throw runtime_error(values.error());
        }

        arguments = std::move(*values);
    }

    while (!recordings.empty()) {
        if (recordings.size() < 3 || recordings.front() != "--recording") {
            throw runtime_error(community_messages().text("cli.script_run_usage"));
        }
        const std::string name(recordings[1]);
        if (arguments.contains(name) || !parsed->input_types.contains(name) || parsed->input_types.at(name) != "object") {
            throw runtime_error("Choose a distinct object input for each recording.");
        }

        auto profile = capture_profile(std::filesystem::path(recordings[2]));
        if (!profile) {
            throw runtime_error(profile.error());
        }
        arguments.emplace(name, std::move(*profile));
        recordings = recordings.subspan(3);
    }

    if (const auto valid = validate_program_inputs(*parsed, arguments); !valid) {
        throw runtime_error(valid.error());
    }

    if (!options.program_sessions.empty()) {
        if (options.program_sessions.size() > 1) {
            const bool packet_handlers = std::ranges::all_of(parsed->handlers, [](const auto& handler) {
                return handler.kind == ProgramEventKind::Packet || handler.kind == ProgramEventKind::Timer;
            });

            const auto requires_host = find_program_step(*parsed, [](const auto& step) {
                return step.action == ProgramAction::Send ||
                    step.action == ProgramAction::Replace ||
                    step.action == ProgramAction::NetworkDelay ||
                    step.action == ProgramAction::Minecraft ||
                    program_step_reads_live_state(step);
            });

            if (
                !packet_handlers ||
                !parsed->datasets.empty() ||
                !parsed->webhooks.empty() ||
                program_inputs_require_session(arguments) ||
                requires_host
            ) {
                throw runtime_error("Multiple sessions support independent packet observation only. Use one explicit session for live targets, packet changes or external outputs.");
            }
        }

        if (!parsed->handlers.empty()) {
            program_state = parsed->handlers.front().state;
            observation_program = program_accepts_observation_session(*parsed);
        }

        set_packet_observer([this](uint64_t number, const PlayPacketEvent& event) {
            if (options.program_sessions.contains(number)) {
                bind_program(number, &event);
            }
        });

        for (const auto number : options.program_sessions) {
            SynchronizedOutput(cout) << "Waiting for session " << number << ". Press Ctrl+C to stop.\n";
        }
        cout.flush();
        report_program();
        return;
    }

    const auto accepted = start_script(0, program, nullptr, {}, arguments);

    if (!accepted) {
        throw runtime_error(accepted.error());
    }

    program_run = *accepted;
    report_program();
    context.run();

    const auto result = program_runner->snapshot();

    if (result.phase == ProgramPhase::Failed || result.phase == ProgramPhase::TimedOut) {
        throw runtime_error(program_runner->status());
    }

    if (result.deliveries.failed || result.deliveries.cancelled || result.deliveries.expired || result.datasets.rejected) {
        throw runtime_error("Program evaluation finished with unsuccessful outputs. Check the reported counts.");
    }
}

void ProxyApplication::bind_program(uint64_t number, const PlayPacketEvent* first) {
    const auto observer = observers.find(number);
    if (options.program_sessions.size() > 1 && observer == observers.end()) {
        return;
    }

    if (observer != observers.end() && observer->second->phase() != ProgramPhase::Idle) {
        if (first) {
            observer->second->observer()(number, *first);
        }

        return;
    }

    for (const auto& session : session_snapshots()) {
        if (session.number != number || session.state != program_state || (!session.can_run_packet_handler() && !(observation_program && session.can_observe_entities()))) {
            continue;
        }

        if (observer != observers.end()) {
            auto& runner = *observer->second;
            const auto message = runner.run(number, *session.protocol, program, nullptr, {}, arguments);
            SynchronizedOutput(cout) << "[Session " << number << "] " << message << '\n';

            if (runner.phase() == ProgramPhase::Idle) {
                observers.erase(observer);
            } else if (first) {
                runner.observer()(number, *first);
            }

            return;
        }

        const auto accepted = start_script(number, program, nullptr, {}, arguments);

        if (!accepted) {
            throw runtime_error(accepted.error());
        }

        program_run = *accepted;
        set_packet_observer({});

        if (first) {
            program_runner->observer()(number, *first);
        }

        break;
    }
}

void ProxyApplication::report_program() {
    if (options.program_sessions.size() > 1) {
        bool waiting = false;
        bool active = false;

        for (const auto number : options.program_sessions) {
            bind_program(number);
        }

        for (const auto& [number, runner] : observers) {
            if (runner->phase() == ProgramPhase::Idle) {
                waiting = true;
            } else {
                SynchronizedOutput(cout) << "[Session " << number << "] " << runner->status() << '\n';
                active |= runner->snapshot().active();
            }
        }

        cout.flush();

        if (!waiting && !active) {
            return;
        }
    } else if (!program_run && !options.program_sessions.empty()) {
        bind_program(*options.program_sessions.begin());
    }

    if (program_run) {
        const auto view = script_snapshot();

        if (view.run_id != program_run) {
            return;
        }

        SynchronizedOutput(cout) << program_runner->status() << '\n';
        cout.flush();

        if (!view.active()) {
            if (options.program_sessions.empty()) {
                if (view.output) {
                    if (view.output->omitted) {
                        cout << "Earlier results omitted: " << view.output->omitted << '\n';
                    }
                    for (const auto& entry : view.output->entries) {
                        cout << "show [" << entry->line << "] " << entry->display() << '\n';
                    }
                }

                context.stop();
            }

            return;
        }
    }

    program_timer.expires_after(program_run || !observers.empty() ? std::chrono::seconds(1) : std::chrono::milliseconds(100));
    program_timer.async_wait([this](const error_code& error) {
        if (!error) {
            report_program();
        }
    });
}

void ProxyApplication::run_interactive(ProxySettings settings, const path& settings_file, string message) {
    if (!TerminalUi::supported()) {
        throw runtime_error(community_messages().text("tui.proxyapplication.launching_without_arguments_requires_an_interactive_terminal_use_mode"));
    }

    ProxyConnectionAccess connection;
    connection.settings = std::move(settings);
    connection.settings_path = settings_file.string();
    connection.message = std::move(message);

    std::error_code settings_error;
    connection.settings_saved = !connection.settings.server_address.empty() &&
        connection.message.empty() &&
        std::filesystem::is_regular_file(settings_file, settings_error);

    connection.snapshot = [this] {
        return connection_status;
    };
    connection.start = [this](const ProxySettings& settings) {
        return begin_start(settings);
    };
    connection.stop = [this] {
        if (capture) {
            tui->show_progress(community_messages().text("tui.proxyapplication.finishing_recording"));
        }

        stop_proxy();
    };
    connection.validate = [](const ProxySettings& settings) -> std::expected<void, string> {
        const auto parsed = parse_proxy_settings(settings);

        if (!parsed) {
            return std::unexpected(parsed.error());
        }

        return {};
    };
    connection.save = [settings_file](const ProxySettings& settings) {
        return save_proxy_settings(settings_file, settings);
    };

    start_ui(std::move(connection));
    context.run();

    shutdown();
}

UpstreamTarget ProxyApplication::resolve_target() {
    tcp::resolver resolver(context);
    error_code error;
    const auto targets = resolver.resolve(options.target_host, to_string(options.target_port), error);

    if (error || targets.empty()) {
        throw runtime_error(community_messages().text("tui.proxyapplication.could_not_resolve_target_host", {{"host", options.target_host}, {"port", to_string(options.target_port)}}));
    }

    return {options.target_host, options.target_port, targets.begin()->endpoint()};
}

void ProxyApplication::start_ui(ProxyConnectionAccess connection) {
    if (proxy) {
        proxy->enable_history();
        initialize_runners();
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
        auto lines = status_report();

        if (proxy) {
            const auto endpoint = proxy->listen_endpoint();
            const auto address = endpoint.address().to_string();
            const auto listener = (endpoint.address().is_v6() ? '[' + address + ']' : address) + ':' + to_string(endpoint.port());
            lines.insert(lines.begin(), {community_messages().text("tui.proxyapplication.connection_status_listening", {{"listener", listener}})});
        } else {
            lines.insert(lines.begin(), {connection_status.state == ProxyConnectionState::Starting ? community_messages().text("tui.proxyapplication.connection_status_starting") : community_messages().text("tui.proxyapplication.connection_status_stopped")});

            if (connection_status.state == ProxyConnectionState::Stopped &&
                !connection_status.message.empty() &&
                connection_status.message != "Proxy stopped.") {
                lines.push_back({community_messages().text("tui.proxyapplication.proxy_error", {{"connection_status_message", connection_status.message}}), false, true});
            }
        }

        return lines;
    };

    tui = make_unique<TerminalUi>(context, read_sessions, read_history, std::move(drafts), read_status, std::move(interception), std::move(scripts), std::move(connection));
    configure_research_workspaces(script_directory);
    tui->start();
}

void ProxyApplication::on_started() {
    if (tui) {
        tui->reset_workspaces();
        configure_research_workspaces(default_script_directory());
    }
}

void ProxyApplication::on_stopped() {
    program_timer.cancel();
    set_packet_observer({});

    if (tui) {
        tui->set_fingerprint_workspace({});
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

    if (capture && observations) {
        const auto progress = observations->progress();

        if (progress.completed < progress.accepted) {
            SynchronizedOutput(std::cerr) << community_messages().text("tui.proxyapplication.finishing_recording") << '\n';
        }
    }

    stop_proxy();

    if (tui) {
        SynchronizedOutput(cout) << community_messages().text("tui.proxyapplication.tui_closed_proxy_stopped");
    }
}

}
