// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include <stdexcept>
#include <system_error>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::move;
using std::runtime_error;
using std::string;
using std::filesystem::path;

void ProxyApplication::run_interactive(ProxySettings settings, const path& settings_file, string message) {
    if (!TerminalUi::supported()) {
        throw runtime_error("Launching without arguments requires an interactive terminal. Use --mode and endpoints for headless operation.");
    }
    ProxyConnectionAccess connection;
    connection.settings = move(settings);
    connection.settings_path = settings_file.string();
    connection.message = move(message);
    std::error_code settings_error;
    connection.settings_saved = !connection.settings.server_address.empty() && connection.message.empty() &&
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
    start_ui(move(connection));
    signals.async_wait([this](const error_code& error, int) {
        if (!error) {
            context.stop();
        }
    });
    context.run();
    shutdown();
}

}
