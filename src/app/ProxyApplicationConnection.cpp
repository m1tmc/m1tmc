#include "app/ProxyApplication.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <exception>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using boost::asio::ip::tcp;
using boost::asio::error::address_in_use;
using boost::asio::steady_timer;
using boost::system::error_code;
using boost::system::system_error;
using std::expected;
using std::filesystem::path;
using std::make_unique;
using std::move;
using std::runtime_error;
using std::string;
using std::to_string;
using std::uint64_t;
using std::unexpected;

void ProxyApplication::run_interactive(ProxySettings settings, const path& settings_file, string message) {
    if (!TerminalUi::supported()) {
        throw runtime_error("Launching without arguments requires an interactive terminal. Use --mode and endpoints for headless operation.");
    }
    ProxyConnectionAccess connection;
    connection.settings = move(settings);
    connection.settings_path = settings_file.string();
    connection.message = move(message);
    connection.snapshot = [this] {
        return connection_status;
    };
    connection.start = [this](const ProxySettings& settings) {
        return begin_start(settings);
    };
    connection.stop = [this] {
        stop_proxy();
    };
    connection.save = [settings_file](const ProxySettings& settings) {
        return save_proxy_settings(settings_file, settings);
    };
    start_ui(move(connection));
    signals.async_wait([this](const error_code& error, int) {
        if (!error) {
            context.stop();
        }
    });
    context.run();
    shutdown();
}

expected<void, string> ProxyApplication::begin_start(const ProxySettings& settings) {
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
    options = move(*parsed);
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

void ProxyApplication::handle_resolved_target(const error_code& error, const tcp::resolver::results_type& targets, uint64_t generation) {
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
        connection_status.state = ProxyConnectionState::Listening;
        connection_status.message = "Proxy listening. Connect Minecraft to " + connection_status.listen + '.';
    } catch (const std::exception& failure) {
        stop_proxy();
        connection_status.message = "Could not start proxy: " + string(failure.what());
    }
}

void ProxyApplication::finish_start(const UpstreamTarget& target) {
    start_capture();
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
    tui->reset_workspaces();
    configure_research_workspaces(default_script_directory());
    proxy->start();
}

void ProxyApplication::cancel_startup() {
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
