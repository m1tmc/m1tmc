#include "app/ProxySettings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <unistd.h>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::filesystem::path;
using std::ifstream;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_SETTINGS_BYTES = 32768;
constexpr size_t MAXIMUM_SETTING_CHARACTERS = 4096;
constexpr int SETTINGS_FORMAT_VERSION = 1;

string environment_path(const char* name) {
    const char* value = std::getenv(name);
    if (!value || !*value) {
        return {};
    }
    return value;
}

bool valid_setting(string_view value) {
    return value.size() <= MAXIMUM_SETTING_CHARACTERS && std::ranges::none_of(value, [](unsigned char character) {
        return character < ' ' || character == 127;
    });
}

struct SettingsOutput {
    path file;
    int descriptor = -1;

    ~SettingsOutput() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
        std::error_code error;
        std::filesystem::remove(file, error);
    }
};

}

ProxySettings default_proxy_settings() {
    ProxySettings settings;
    const auto runtime = environment_path("XDG_RUNTIME_DIR");
    if (!runtime.empty()) {
        settings.agent_socket = (path(runtime) / "m1tmc-agent.sock").string();
    }
    return settings;
}

path default_proxy_settings_path() {
    const auto config = environment_path("XDG_CONFIG_HOME");
    if (!config.empty() && path(config).is_absolute()) {
        return path(config) / "m1tmc" / "settings.json";
    }
    const auto home = environment_path("HOME");
    if (home.empty()) {
        return {};
    }
    return path(home) / ".config" / "m1tmc" / "settings.json";
}

expected<ProxyOptions, string> parse_proxy_settings(const ProxySettings& settings) {
    if (settings.server_address.empty()) {
        return unexpected("Enter the Minecraft server address in Settings.");
    }
    const vector<string_view> values{
        settings.server_address, settings.server_port, settings.listen_address, settings.listen_port, settings.mode,
        settings.agent_socket, settings.capture_path, settings.capture_payload, settings.capture_direction,
        settings.capture_packets, settings.capture_maximum_bytes
    };
    if (!std::ranges::all_of(values, valid_setting)) {
        return unexpected("Settings must contain at most 4096 characters per field and no control characters.");
    }
    if (settings.mode == "agent-intercept" && settings.agent_socket.empty()) {
        return unexpected("Set the Java agent socket path in Settings, or choose another mode.");
    }
    if (settings.capture_enabled && settings.capture_path.empty()) {
        return unexpected("Choose a capture file path in Settings.");
    }
    vector<string_view> arguments{"--mode", settings.mode, "--tui", "on"};
    if (settings.mode == "agent-intercept") {
        arguments.insert(arguments.end(), {"--agent-socket", settings.agent_socket});
    }
    if (settings.capture_enabled) {
        arguments.insert(arguments.end(), {"--capture", settings.capture_path, "--capture-payload", settings.capture_payload,
            "--capture-direction", settings.capture_direction, "--capture-packets", settings.capture_packets, "--capture-max-bytes", settings.capture_maximum_bytes});
    }
    arguments.insert(arguments.end(), {settings.listen_address, settings.listen_port, settings.server_address, settings.server_port});
    return parse_proxy_options(arguments);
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
        return unexpected("Could not determine the settings directory; set XDG_CONFIG_HOME or HOME.");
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
        data = document.dump(2) + '\n';
    } catch (const json::exception&) {
        return unexpected("Settings contain invalid text.");
    }
    std::error_code error;
    if (!file.parent_path().empty()) {
        std::filesystem::create_directories(file.parent_path(), error);
    }
    if (error) {
        return unexpected("Could not create the settings directory: " + error.message());
    }
    string temporary = file.string() + ".XXXXXX";
    const int descriptor = mkstemp(temporary.data());
    if (descriptor < 0) {
        return unexpected("Could not create the settings file.");
    }
    SettingsOutput output{temporary, descriptor};
    size_t offset = 0;
    while (offset < data.size()) {
        const auto written = ::write(descriptor, data.data() + offset, data.size() - offset);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return unexpected("Could not write the settings file; previous settings were kept.");
        }
        offset += static_cast<size_t>(written);
    }
    if (::close(descriptor) != 0) {
        output.descriptor = -1;
        return unexpected("Could not close the settings file; previous settings were kept.");
    }
    output.descriptor = -1;
    std::filesystem::rename(output.file, file, error);
    if (error) {
        return unexpected("Could not save settings: " + error.message());
    }
    return {};
}

}
