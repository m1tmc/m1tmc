// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include <stdexcept>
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

}
