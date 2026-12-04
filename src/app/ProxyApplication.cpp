// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include "ui/localization/Localization.hpp"
#include "platform/SynchronizedOutput.hpp"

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
    prepare_listener(target, false);

    if (options.tui) {
        start_ui();
    }

    proxy->start();
    context.run();

    shutdown();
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
        SynchronizedOutput(cout) << community_messages().text("tui.proxyapplication.tui_closed_proxy_stopped");
    }
}

}
