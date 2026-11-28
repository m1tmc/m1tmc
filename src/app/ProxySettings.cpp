// SPDX-License-Identifier: MPL-2.0

#include "app/ProxySettings.hpp"

#include "platform/Files.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <system_error>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::ifstream;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SETTINGS_BYTES = 32768;
constexpr size_t MAXIMUM_SETTING_CHARACTERS = 4096;
constexpr int SETTINGS_FORMAT_VERSION = 1;

bool valid_setting(string_view value) {
    return value.size() <= MAXIMUM_SETTING_CHARACTERS &&
        std::ranges::none_of(value, [](unsigned char character) { return character < ' ' || character == 127; });
}

}

path default_proxy_settings_path() {
    const auto directory = configuration_directory();
    return directory.empty() ? path{} : directory / "settings.json";
}

expected<ProxyOptions, string> parse_proxy_settings(const ProxySettings& settings) {
    if (settings.server_address.empty()) {
        return unexpected("Enter the Minecraft server address in Settings.");
    }

    const vector<string_view> values{
        settings.server_address,
        settings.server_port,
        settings.listen_address,
        settings.listen_port,
        settings.mode,
        settings.agent_socket,
        settings.capture_path,
        settings.capture_payload,
        settings.capture_direction,
        settings.capture_packets,
        settings.capture_maximum_bytes,
        settings.play_log
    };

    if (!std::ranges::all_of(values, valid_setting)) {
        return unexpected("Settings must contain at most 4096 characters per field and no control characters.");
    }

    if (settings.mode == "agent-intercept" && settings.agent_socket.empty()) {
        return unexpected("Set an Agent socket path in a private directory and use the same -Dm1tmc.agent.socket JVM argument in Minecraft. Restart Minecraft after changing JVM arguments.");
    }
    if (settings.capture_enabled && settings.capture_path.empty()) {
        return unexpected("Choose a capture file path in Settings.");
    }

    vector<string_view> arguments{"--mode", settings.mode, "--play-log", settings.play_log};

    if (settings.mode == "agent-intercept") {
        arguments.insert(arguments.end(), {"--agent-socket", settings.agent_socket});
    }
    if (settings.capture_enabled) {
        arguments.insert(arguments.end(), {
            "--capture", settings.capture_path,
            "--capture-payload", settings.capture_payload,
            "--capture-direction", settings.capture_direction,
            "--capture-packets", settings.capture_packets,
            "--capture-max-bytes", settings.capture_maximum_bytes
        });
    }
    arguments.insert(arguments.end(), {settings.listen_address, settings.listen_port, settings.server_address, settings.server_port});

    auto parsed = parse_proxy_options(arguments);

    if (parsed) {
        parsed->tui = true;
    }

    return parsed;
}

expected<ProxySettings, string> load_proxy_settings(const path& file) {
    std::error_code error;

    if (file.empty() || !std::filesystem::exists(file, error)) {
        if (error) {
            return unexpected("Could not read saved settings: " + error.message());
        }

        return default_proxy_settings();
    }

    if (std::filesystem::file_size(file, error) > MAXIMUM_SETTINGS_BYTES || error) {
        return unexpected("Saved settings must be a readable file no larger than 32768 bytes.");
    }

    ifstream input(file, std::ios::binary);

    if (!input) {
        return unexpected("Could not read saved settings.");
    }

    string text(MAXIMUM_SETTINGS_BYTES + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(input.gcount()));

    if (input.bad() || text.size() > MAXIMUM_SETTINGS_BYTES) {
        return unexpected("Could not read saved settings.");
    }

    try {
        const auto document = json::parse(text);

        if (!document.is_object() || document.at("version") != SETTINGS_FORMAT_VERSION) {
            return unexpected("Saved settings use an unsupported format.");
        }

        auto settings = default_proxy_settings();
        settings.server_address = document.value("server_address", settings.server_address);
        settings.server_port = document.value("server_port", settings.server_port);

        settings.listen_address = document.value("listen_address", settings.listen_address);
        settings.listen_port = document.value("listen_port", settings.listen_port);

        settings.mode = document.value("mode", settings.mode);
        settings.agent_socket = document.value("agent_socket", settings.agent_socket);

        settings.capture_enabled = document.value("capture_enabled", settings.capture_enabled);
        settings.capture_path = document.value("capture_path", settings.capture_path);
        settings.capture_payload = document.value("capture_payload", settings.capture_payload);
        settings.capture_direction = document.value("capture_direction", settings.capture_direction);
        settings.capture_packets = document.value("capture_packets", settings.capture_packets);
        settings.capture_maximum_bytes = document.value("capture_maximum_bytes", settings.capture_maximum_bytes);

        settings.play_log = document.value("play_log", settings.play_log);

        const auto parsed = parse_proxy_settings(settings);

        if (!parsed) {
            return unexpected("Saved settings are invalid: " + parsed.error());
        }

        return settings;
    } catch (const json::exception&) {
        return unexpected("Saved settings contain invalid JSON or field types.");
    }
}

expected<void, string> save_proxy_settings(const path& file, const ProxySettings& settings) {
    const auto parsed = parse_proxy_settings(settings);

    if (!parsed) {
        return unexpected(parsed.error());
    }

    if (file.empty()) {
        return unexpected("Could not determine the user configuration directory.");
    }

    string data;

    try {
        json document;
        document["version"] = SETTINGS_FORMAT_VERSION;

        document["server_address"] = settings.server_address;
        document["server_port"] = settings.server_port;

        document["listen_address"] = settings.listen_address;
        document["listen_port"] = settings.listen_port;

        document["mode"] = settings.mode;
        document["agent_socket"] = settings.agent_socket;

        document["capture_enabled"] = settings.capture_enabled;
        document["capture_path"] = settings.capture_path;
        document["capture_payload"] = settings.capture_payload;
        document["capture_direction"] = settings.capture_direction;
        document["capture_packets"] = settings.capture_packets;
        document["capture_maximum_bytes"] = settings.capture_maximum_bytes;

        document["play_log"] = settings.play_log;

        data = document.dump(2) + '\n';
    } catch (const json::exception&) {
        return unexpected("Settings contain invalid text.");
    }

    return atomic_save(file, data);
}

}
