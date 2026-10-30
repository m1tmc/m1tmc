// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "app/ProxySettings.hpp"
#include "ui/workspaces/TuiConnection.hpp"

#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <regex>

namespace {

using m1tmc::default_proxy_settings;
using m1tmc::load_proxy_settings;
using m1tmc::parse_proxy_settings;
using m1tmc::ProxyConnectionAccess;
using m1tmc::ProxyConnectionSnapshot;
using m1tmc::ProxyConnectionState;
using m1tmc::ProxyMode;
using m1tmc::ProxySettings;
using m1tmc::save_proxy_settings;
using m1tmc::TuiConnection;
using m1tmc::test::require;
using std::expected;
using std::ofstream;
using std::regex;
using std::regex_replace;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::unexpected;
using std::filesystem::path;

struct Directory {
    path root;

    Directory() {
        root = m1tmc::test::temporary_directory("m1t-");
    }

    ~Directory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

ProxySettings relay_settings() {
    auto settings = default_proxy_settings();
    settings.mode = "relay";
    settings.server_address = "localhost";
    return settings;
}

void test_settings_validation() {
    const auto defaults = default_proxy_settings();

    require(defaults.listen_address == "127.0.0.1" && defaults.listen_port == "25565", "A new setup must use Minecraft's default port on loopback.");
    require(!parse_proxy_settings(default_proxy_settings()), "A new user must choose a server before starting.");

    auto settings = relay_settings();
    const auto relay = parse_proxy_settings(settings);

    require(relay && relay->tui && relay->mode == ProxyMode::Relay && !relay->agent_socket,
        "Relay settings must use the shared CLI parser and ignore an unused agent socket.");

    settings.server_port = "65536";

    require(!parse_proxy_settings(settings), "Settings must reject out-of-range ports before networking.");

    settings.server_port = "25565";
    settings.listen_address = "localhost";

    require(!parse_proxy_settings(settings), "The local listener must use a numeric IP address.");

    settings.listen_address = "127.0.0.1";
    for (const auto* host : {"mc.example.net:25570", "https://mc.example.net", "mc.example.net/path", "mc.example.net ", "[::1]"}) {
        settings.server_address = host;
        const auto invalid = parse_proxy_settings(settings);

        require(!invalid && invalid.error().contains("separately"), "Pasted URLs and host:port values must explain the separate server fields before DNS lookup.");
    }
    settings.server_address = "2001:db8::1";
    const auto ipv6 = parse_proxy_settings(settings);

    require(ipv6 && ipv6->target_host == settings.server_address, "An unbracketed IPv6 destination must remain valid.");

    settings.server_address = "localhost";
    settings.mode = "agent-intercept";
    settings.agent_socket.clear();

    const auto missing_agent = parse_proxy_settings(settings);

    require(!missing_agent && missing_agent.error().contains("-Dm1tmc.agent.socket"), "A missing agent socket must explain the matching Minecraft JVM argument.");

    const std::array<string_view, 6> cli{"--mode", "relay", "127.0.0.1", "25565", "mc.example.net:25570", "25565"};
    const auto invalid_cli = m1tmc::parse_proxy_options(cli);

    require(!invalid_cli && invalid_cli.error().contains("separately"), "CLI and interactive setup must share the host/port diagnostic.");

    settings.mode = "relay";
    settings.capture_enabled = true;

    require(!parse_proxy_settings(settings), "Enabled capture must require an output path.");

    settings.capture_path = "capture with spaces.jsonl";
    settings.capture_direction = "c2s";
    settings.capture_packets = "0x34,10";
    settings.capture_maximum_bytes = "0";
    const auto capture = parse_proxy_settings(settings);

    require(
        capture && capture->capture_path->string() == settings.capture_path && capture->capture.maximum_bytes == 0 && capture->capture.packet_ids.size() == 2,
        "Settings must preserve capture paths, filters and unlimited output without separate parsing rules.");

    settings.server_address = "localhost\x1b[31m";

    require(!parse_proxy_settings(settings), "Control characters must not enter terminal settings or connection labels.");
}

void test_settings_files() {
    Directory directory;
    const auto file = directory.root / "config" / "settings.json";
    const auto missing = load_proxy_settings(file);

    require(missing && missing->server_address.empty(), "Missing settings must open a fresh setup without creating a file.");
    require(!std::filesystem::exists(file), "Loading defaults must not write settings.");

    auto settings = relay_settings();
    settings.capture_enabled = true;
    settings.capture_path = "records/session with spaces.jsonl";
    settings.listen_port = "25566";

    require(save_proxy_settings(file, settings).has_value(), "Saving valid settings must create the user settings directory.");

    const auto loaded = load_proxy_settings(file);

    require(loaded && loaded->mode == settings.mode && loaded->capture_enabled && loaded->capture_path == settings.capture_path,
        "Settings must survive a save/load round trip.");
    require(loaded->listen_port == "25566", "A saved custom listener port must survive a change to application defaults.");

    settings.server_port = "0";

    require(!save_proxy_settings(file, settings), "Invalid settings must not replace the previous valid file.");

    const auto retained = load_proxy_settings(file);

    require(retained && retained->server_port == "25565", "A rejected save must preserve previous settings.");

    settings.server_port = "25565";
    settings.server_address = "another-server";

    require(save_proxy_settings(file, settings).has_value(), "A valid update must replace the settings atomically.");
    require(load_proxy_settings(file)->server_address == "another-server", "The updated settings must be readable immediately.");

    for (const auto& entry : std::filesystem::directory_iterator(file.parent_path())) {
        require(entry.path() == file, "A completed save must not leave temporary files behind.");
    }
    for (const string contents : {"not json", "{\"version\":2}", "{\"version\":1,\"server_port\":false}"}) {
        ofstream output(file, std::ios::trunc);
        output << contents;
        output.close();

        require(!load_proxy_settings(file), "Corrupt or incompatible settings must report an error without silently replacing the file.");
    }
    ofstream output(file, std::ios::trunc);
    output << string(32769, ' ');
    output.close();

    require(!load_proxy_settings(file), "Oversized settings must be bounded before JSON parsing.");
}

void test_connection_keyboard_and_paste() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    unsigned stops = 0;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings_path = "/settings.json";
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    access.start = [&snapshot, &starts](const ProxySettings&) -> expected<void, string> {
        ++starts;
        snapshot.state = ProxyConnectionState::Starting;
        return {};
    };
    access.stop = [&snapshot, &stops] {
        ++stops;
        snapshot = {};
        snapshot.message = "Proxy stopped.";
    };
    access.save = [](const ProxySettings&) -> expected<void, string> {
        return {};
    };
    TuiConnection connection(access);

    require(connection.render(100, 28).contains("Home"), "No-argument setup must initially show Home.");

    connection.key('\t');
    connection.key('\t');
    connection.paste(' ');
    connection.paste('\n');

    require(starts == 0, "Pasted whitespace must never activate Start or another button.");

    connection.key('\r');

    require(starts == 1 && !connection.workspace_visible(), "Start must wait for the real listener before entering the workbench.");

    snapshot.state = ProxyConnectionState::Listening;
    connection.refresh();

    require(connection.workspace_visible(), "Successful startup must open the workbench.");

    connection.stop();

    require(stops == 1 && !connection.workspace_visible(), "Stopping must return to Home without quitting the application.");

    const auto stopped = connection.render(100, 28);

    require(stopped.contains("Proxy stopped.") && !stopped.contains("\x1b[91m"), "Normal shutdown must not be displayed as an error.");

    snapshot.message = "Could not listen: address already in use.";
    connection.refresh();
    const auto failed = connection.render(100, 28);

    require(failed.contains(snapshot.message) && failed.contains("\x1b[91m"), "Stopped proxy failures must retain their message and error styling.");

    connection.stop();

    require(!connection.render(100, 28).contains("\x1b[91m"), "A normal stop must clear previous error styling.");

    connection.configure();
    const auto compact = connection.render(59, 18);

    require(
        compact.contains("Settings") && compact.contains("Minecraft port"), "The local Minecraft port must be visible in basic settings even in a 60-column terminal.");
    require(connection.render(40, 10).contains("Resize"), "Undersized terminals must show an actionable size message.");
}

void test_first_connection_help() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    access.start = [&starts](const ProxySettings&) -> expected<void, string> {
        ++starts;
        return {};
    };
    access.stop = [] {};
    access.save = [](const ProxySettings&) -> expected<void, string> {
        return {};
    };
    TuiConnection connection(access);
    const auto home = connection.render(79, 24);

    require(home.contains("First connection") && home.contains("Setup help"), "A fresh Home must make setup and its help discoverable at 80x24.");

    connection.key('?');
    const auto help = connection.render(79, 24);

    require(help.contains("-javaagent:") && help.contains("Direct Connection") && help.contains("127.0.0.1:25565"),
        "Setup help must show the agent argument and the actual Minecraft connection address.");
    require(help.contains("README.md") && help.contains("Recording is optional"), "The complete basic guide must fit the supported terminal size.");
    require(starts == 0, "Reading setup help must never start networking.");

    connection.key(27);

    require(connection.render(79, 24).contains("Start proxy"), "Escape must return from setup help to Home.");

    snapshot.state = ProxyConnectionState::Listening;
    snapshot.listen = "127.0.0.1:25566";
    connection.refresh();
    const auto navigation = connection.render_navigation(79);

    require(navigation.contains("LISTENING") && navigation.contains(snapshot.listen), "The Minecraft address must stay visible above the workbench after startup.");

    connection.key('?');

    require(connection.render(79, 24).contains(snapshot.listen), "Setup help must follow a custom active listener instead of repeating the default port.");
}

string mouse_at(const string& frame, string_view label, int flags) {
    const auto plain = regex_replace(frame, regex("\x1b\\[[0-9;]*m"), "");
    size_t row = 1;
    size_t start = 0;
    while (start < plain.size()) {
        const auto end = plain.find('\n', start);
        const auto line = plain.substr(start, end - start);
        const auto column = line.find(label);
        if (column != string::npos) {
            const int x = ftxui::string_width(line.substr(0, column)) + 1;
            return "\x1b[<" + to_string(flags) + ';' + to_string(x) + ';' + to_string(row) + 'M';
        }
        if (end == string::npos) {
            break;
        }
        start = end + 1;
        ++row;
    }
    throw runtime_error("Mouse test could not find a visible control: " + string(label));
}

void test_navigation_and_mouse() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    unsigned stops = 0;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    access.start = [&snapshot, &starts](const ProxySettings&) -> expected<void, string> {
        ++starts;
        snapshot.state = ProxyConnectionState::Starting;
        snapshot.listen = "127.0.0.1:25565";
        return {};
    };
    access.stop = [&snapshot, &stops] {
        ++stops;
        snapshot = {};
    };
    access.save = [](const ProxySettings&) -> expected<void, string> {
        return {};
    };
    TuiConnection connection(access);
    const auto initial = connection.render(100, 28);
    const auto first_row = initial.substr(0, initial.find('\n'));

    require(first_row.contains("Home") && first_row.contains("Settings") && first_row.contains("Workbench"),
        "Navigation must share the top row instead of occupying a sidebar.");

    connection.escape(mouse_at(initial, "Workbench", 0));

    require(connection.render(100, 28) == initial, "Unavailable Workbench must remain visible without accepting clicks or focus.");

    connection.escape(mouse_at(initial, "Configure", 35));

    require(connection.render(100, 28) != initial && starts == 0, "Pointer movement must highlight an unfocused button without activating it.");

    connection.escape("\x1b[<35;100;28M");

    require(connection.render(100, 28) == initial, "Hover highlighting must clear when the pointer leaves the button.");

    connection.escape(mouse_at(initial, "Start proxy", 32));

    require(starts == 0, "Moving with the left button down must not activate Start.");

    const auto start_press = mouse_at(initial, "Start proxy", 0);
    auto start_release = start_press;
    start_release.back() = 'm';
    connection.escape(start_press);
    connection.escape(start_release);

    require(starts == 1 && !connection.workspace_visible(), "One click must start once and wait for the listener.");

    snapshot.state = ProxyConnectionState::Listening;
    connection.refresh();

    require(connection.workspace_visible(), "Listening must enable and open Workbench.");

    const auto navigation = connection.render_navigation(99);

    require(navigation.contains("Home") && navigation.contains("Workbench"), "Top navigation must remain available above the live workbench.");

    connection.escape(mouse_at(navigation, "Settings", 35));

    require(connection.render_navigation(99) != navigation && connection.workspace_visible(), "Hover must work in the workbench without changing pages.");

    connection.escape(mouse_at(navigation, "Home", 0));

    require(!connection.workspace_visible() && stops == 0, "Home navigation must keep the active proxy running.");

    const auto home = connection.render(100, 28);
    connection.escape(mouse_at(home, "Workbench", 0));

    require(connection.workspace_visible(), "A running proxy must allow returning to Workbench by mouse.");

    snapshot = {};
    connection.refresh();

    require(!connection.workspace_visible(), "A stopped proxy must return to Home and disable Workbench.");

    const auto stopped = connection.render(100, 28);
    for (const string sequence : {"\x1b[<35;1M", "\x1b[<35;0;1M", "\x1b[<35;1;1;2M", "\x1b[<999999999999;1;1M"}) {
        connection.escape(sequence);
    }

    require(connection.render(100, 28) == stopped && starts == 1, "Malformed mouse sequences must leave navigation and actions unchanged.");
}

}

int main() {
    ftxui::Terminal::SetColorSupport(ftxui::Terminal::Palette16);
    test_settings_validation();
    test_settings_files();
    test_connection_keyboard_and_paste();
    test_first_connection_help();
    test_navigation_and_mouse();
}
