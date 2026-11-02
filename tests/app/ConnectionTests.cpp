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
    for (const auto* host : {"mc.example.net:25570", "https://mc.example.net", "mc.example.net/path", "mc.example.net ", "[::1]", "[::1]:25565",
             "[2001:db8::1]", "[fe80::1%3]:25565"}) {
        settings.server_address = host;
        const auto invalid = parse_proxy_settings(settings);

        require(!invalid && invalid.error().contains("separately"), "Settings must explain separate host and port fields before DNS lookup: " + string(host));
        const std::array<string_view, 6> cli{"--mode", "relay", "127.0.0.1", "25565", host, "25565"};
        const auto invalid_cli = m1tmc::parse_proxy_options(cli);

        require(!invalid_cli && invalid_cli.error().contains("separately"), "CLI must explain separate host and port fields before DNS lookup: " + string(host));
    }
    for (const auto* host : {"localhost", "mc.example.net", "127.0.0.1", "::1", "2001:db8::1", "::ffff:192.0.2.1", "fe80::1%3"}) {
        settings.server_address = host;
        const auto valid = parse_proxy_settings(settings);

        require(valid && valid->target_host == settings.server_address && valid->target_port == 25565,
            "Hostnames, IPv4 and bare IPv6 addresses must preserve the separately supplied server port.");
    }

    settings.server_address = "localhost";
    settings.mode = "agent-intercept";
    settings.agent_socket.clear();

    const auto missing_agent = parse_proxy_settings(settings);

    require(!missing_agent && missing_agent.error().contains("-Dm1tmc.agent.socket"), "A missing agent socket must explain the matching Minecraft JVM argument.");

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
        compact.contains("Settings") && compact.contains("Local port"), "The local Minecraft port must be visible in basic settings even in a 60-column terminal.");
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

    require(home.contains("Not configured") && home.contains("Configure") && home.contains("Setup help"), "A fresh Home must make setup and its help discoverable at 80x24.");

    connection.key('?');
    const auto help = connection.render(79, 24);

    require(help.contains("-javaagent:") && help.contains("Direct Connection") && help.contains("127.0.0.1:25565"),
        "Setup help must show the agent argument and the actual Minecraft connection address.");
    require(help.contains("README.md") && help.contains("Configure server") && help.contains("3  Start"), "The complete basic guide must fit the supported terminal size.");
    require(starts == 0, "Reading setup help must never start networking.");
    for (const size_t width : {79, 119, 159}) {
        const auto frame = connection.render(width, 24);
        require(frame.contains("1  Configure") && frame.contains("2  Prepare") && frame.contains("3  Start") && frame.contains("-javaagent:"),
            "Setup must retain the three steps and exact agent argument at supported widths.");
    }

    connection.key(27);

    require(connection.render(79, 24).contains("Home | Minecraft") && connection.render(79, 24).contains("Not configured") && starts == 0,
        "Escape must return from setup help to an unconfigured Home without starting networking.");

    snapshot.state = ProxyConnectionState::Listening;
    snapshot.listen = "127.0.0.1:25566";
    snapshot.server = "play.example.net:25565";
    connection.refresh();
    const auto navigation = connection.render_navigation(79);

    require(navigation.contains("LISTENING") && navigation.contains(snapshot.server) && !navigation.contains(snapshot.listen), "The Workbench header must show the upstream server instead of the local join address.");

    connection.key('?');

    require(connection.render(79, 24).contains(snapshot.listen), "Setup help must follow a custom active listener instead of repeating the default port.");
    require(connection.render(119, 28).contains("No selected client session"), "A listening proxy must not imply a Minecraft session.");
    m1tmc::SessionSnapshot session{3, m1tmc::ProtocolState::Login, 772, true, false};
    connection.refresh(session, 1);
    require(connection.render(119, 28).contains(" | Login"), "Setup must show the actual Minecraft login phase.");
    session.state = m1tmc::ProtocolState::Play;
    connection.refresh(session, 1);
    require(connection.render(119, 28).contains(" | Play"), "Setup must show Play only when observed in the selected session.");
}

string mouse_at(const string& frame, string_view label, int flags, bool last = false) {
    const auto plain = regex_replace(frame, regex("\x1b\\[[0-9;]*m"), "");
    size_t row = 1;
    size_t start = 0;
    string position;
    while (start < plain.size()) {
        const auto end = plain.find('\n', start);
        const auto line = plain.substr(start, end - start);
        const auto column = line.find(label);
        if (column != string::npos) {
            const int x = ftxui::string_width(line.substr(0, column)) + 1;
            position = "\x1b[<" + to_string(flags) + ';' + to_string(x) + ';' + to_string(row) + 'M';
            if (!last) {
                return position;
            }
        }
        if (end == string::npos) {
            break;
        }
        start = end + 1;
        ++row;
    }
    if (!position.empty()) {
        return position;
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

    connection.escape(mouse_at(initial, "Start", 32));

    require(starts == 0, "Moving with the left button down must not activate Start.");

    const auto start_press = mouse_at(initial, "Start", 0);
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

void click(TuiConnection& connection, string_view label, size_t columns = 119, size_t rows = 28) {
    const auto frame = connection.render(columns, rows);
    auto pressed = mouse_at(frame, label, 0, label == "Start");
    auto released = pressed;
    released.back() = 'm';
    connection.escape(pressed);
    connection.escape(released);
}

void replace_host(TuiConnection& connection, string_view host) {
    connection.configure();
    connection.key(21);
    for (const unsigned char character : host) {
        connection.key(character);
    }
}

void test_settings_controls_and_lifecycle() {
    Directory directory;
    const auto file = directory.root / "settings.json";
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    unsigned saves = 0;
    bool fail_save = false;
    ProxySettings started;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings_path = file.string();
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    access.validate = [](const ProxySettings& settings) -> expected<void, string> {
        const auto parsed = parse_proxy_settings(settings);
        if (!parsed) {
            return unexpected(parsed.error());
        }
        return {};
    };
    access.start = [&](const ProxySettings& settings) -> expected<void, string> {
        ++starts;
        started = settings;
        snapshot.state = ProxyConnectionState::Starting;
        snapshot.server = settings.server_address + ':' + settings.server_port;
        snapshot.listen = "127.0.0.1:" + settings.listen_port;
        snapshot.mode = settings.mode;
        return {};
    };
    access.stop = [&snapshot] {
        snapshot = {};
    };
    access.save = [&](const ProxySettings& settings) -> expected<void, string> {
        ++saves;
        if (fail_save) {
            return unexpected("Could not save settings.");
        }
        return save_proxy_settings(file, settings);
    };
    TuiConnection connection(access);
    replace_host(connection, "https://mc.example.net");
    click(connection, "Check settings");
    auto frame = connection.render(119, 28);
    require(frame.contains("Invalid") && frame.contains("without a URL") && starts == 0 && saves == 0,
        "Check must reuse the parser without starting or saving, and display its host diagnostic.");
    click(connection, "Save settings");
    require(saves == 0 && !std::filesystem::exists(file), "Invalid settings must not reach persistence.");
    replace_host(connection, "mc.example.net");
    connection.key('\t');
    connection.key(21);
    connection.key('0');
    click(connection, "Check settings");
    require(connection.render(119, 28).contains("Server port must be an integer"), "Port validation must retain the shared diagnostic.");
    connection.configure();
    connection.key('\t');
    connection.key(21);
    for (const unsigned char character : string("25565")) {
        connection.key(character);
    }
    click(connection, "Check settings");
    require(connection.render(119, 28).contains("Not saved | Valid") && starts == 0 && saves == 0,
        "Checking valid configuration must not imply it was saved or applied.");
    click(connection, "Save settings");
    require(saves == 1 && load_proxy_settings(file)->server_address == "mc.example.net" && connection.render(119, 28).contains("Saved | Valid"),
        "Save must persist through the existing format and show the confirmed saved state.");
    click(connection, "Start");
    require(starts == 1 && started.server_address == "mc.example.net" && !connection.workspace_visible(), "Settings Start must use the reviewed values and wait for Listening.");
    snapshot.state = ProxyConnectionState::Listening;
    connection.refresh();
    require(connection.workspace_visible(), "A successful start must preserve automatic Workbench entry.");
    replace_host(connection, "next.example.net");
    frame = connection.render(119, 28);
    require(frame.contains("Unsaved changes") && frame.contains("Running settings unchanged"), "Edited settings must be distinct from the active proxy configuration.");
    fail_save = true;
    click(connection, "Save settings");
    require(connection.render(119, 28).contains("Unsaved changes") && load_proxy_settings(file)->server_address == "mc.example.net" && starts == 1,
        "A failed save must preserve both the saved configuration and the running proxy.");
    fail_save = false;
    click(connection, "Save settings");
    require(starts == 1 && snapshot.server == "mc.example.net:25565" && connection.render(119, 28).contains("Stop to apply edits"),
        "Saving while listening must not restart or reconfigure the running proxy.");
    connection.home();
    frame = connection.render(119, 28);
    require(frame.contains("mc.example.net:25565") && !frame.contains("next.example.net:25565"), "Home must show the actual running destination instead of unsent edits.");
    connection.stop();
    click(connection, "Start");
    require(starts == 2 && started.server_address == "next.example.net", "The next explicit start must apply the saved edits.");
    connection.stop();
    access.settings = *load_proxy_settings(file);
    access.settings_saved = true;
    TuiConnection reloaded(access);
    require(reloaded.render(119, 28).contains("Saved | Valid"), "Loaded settings must retain their confirmed persistence state.");
}

void test_compact_mode_selection() {
    Directory directory;
    const auto file = directory.root / "settings.json";
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    unsigned starts = 0;
    unsigned stops = 0;
    access.start = [&](const ProxySettings&) -> expected<void, string> {
        ++starts;
        return {};
    };
    access.stop = [&] {
        ++stops;
        snapshot = {};
    };
    access.save = [&](const ProxySettings& settings) {
        return save_proxy_settings(file, settings);
    };
    TuiConnection connection(access);
    require(!connection.render(79, 24).contains("[Stop]") && stops == 0, "Stopped Home must offer Start without a redundant Stop action.");
    connection.configure();
    for (const size_t width : {59, 79, 119, 159}) {
        const auto frame = connection.render(width, 24);
        require(frame.contains("Inspect (Java agent)") && frame.contains("Forward only (no agent)") && frame.contains("Inspect (offline server)"),
            "All three modes must remain visible without expanding a dropdown.");
    }
    click(connection, "Inspect (offline server)");
    require(connection.render(119, 28).contains("(*) Inspect (offline server)"), "The selected radio option must remain visibly marked.");
    click(connection, "Save settings");
    require(load_proxy_settings(file)->mode == "offline-intercept", "Mouse mode selection must persist the existing configuration value.");
    connection.configure();
    connection.key('\t');
    connection.key('\t');
    connection.key('\t');
    connection.escape("\x1b[H");
    connection.escape("\x1b[B");
    connection.key('\r');
    click(connection, "Save settings");
    require(load_proxy_settings(file)->mode == "relay" && starts == 0, "Keyboard selection must persist Relay without starting the proxy.");
    snapshot.state = ProxyConnectionState::Starting;
    connection.refresh();
    require(connection.render(79, 24).contains("Start disabled"), "Settings must disable Start during startup.");
    click(connection, "Start disabled");
    require(starts == 0, "Disabled Settings Start must not execute during startup.");
    connection.home();
    require(starts == 0 && !connection.render(79, 24).contains("[Start]") && connection.render(79, 24).contains("[Stop]"),
        "Starting Home must offer Stop without an unavailable Start action.");
    snapshot.state = ProxyConnectionState::Listening;
    snapshot.listen = "127.0.0.1:25565";
    snapshot.message = "Proxy listening. Connect Minecraft to " + snapshot.listen + '.';
    connection.refresh();
    require(!connection.render(79, 24).contains("Proxy listening. Connect Minecraft"), "Listening feedback must use the state and address overview without a repeated footer.");
    click(connection, "Stop");
    require(stops == 1 && connection.render(79, 24).contains("[Start]") && !connection.render(79, 24).contains("[Stop]"),
        "Explicit Stop must restore Start and remove the irrelevant Stop action.");
}

void test_home_session_states_and_layouts() {
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [&snapshot] {
        return snapshot;
    };
    unsigned starts = 0;
    access.start = [&starts](const ProxySettings&) -> expected<void, string> {
        ++starts;
        return {};
    };
    access.stop = [&snapshot] {
        snapshot = {};
    };
    access.save = [](const ProxySettings&) -> expected<void, string> {
        return {};
    };
    TuiConnection connection(access);
    for (const size_t width : {79, 119, 159}) {
        auto frame = connection.render(width, 24);
        require(frame.contains("Minecraft server") && frame.contains("Not configured") && frame.contains("Configure") && frame.contains("Setup help"),
            "Fresh Home must expose the missing server and direct setup actions at every supported width.");
        click(connection, "Start disabled", width, 24);
        require(starts == 0, "A fresh setup must not expose an enabled Start action before a server is entered.");
        snapshot.state = ProxyConnectionState::Listening;
        snapshot.listen = "127.0.0.1:25566";
        connection.refresh();
        frame = connection.render(width, 24);
        require(frame.contains("waiting for Minecraft") && frame.contains("No client connected") && frame.contains(snapshot.listen),
            "Listening must not claim a Minecraft Play session.");
        m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Login, 772, true, false};
        connection.refresh(session, 1);
        frame = connection.render(width, 24);
        require(frame.contains("Login") && !frame.contains(" | Play"), "A logging-in Minecraft client must remain distinct from Play.");
        session.state = m1tmc::ProtocolState::Play;
        session.ready = true;
        connection.refresh(session, 1);
        require(connection.render(width, 24).contains(" | Play"), "Home must use actual session state to report Play.");
        connection.refresh({}, 2);
        require(connection.render(width, 24).contains("2 connections | select in Workbench"), "Multiple unselected clients must not be presented as one invented selected session.");
        connection.stop();
    }
    connection.configure();
    auto frame = connection.render(79, 24);
    require(frame.contains("Server connection") && frame.contains("Minecraft connection") && frame.contains("Capture") && frame.contains("Save settings"),
        "Basic settings must expose coherent groups and pinned actions.");
    click(connection, "Show advanced settings", 79, 24);
    frame = connection.render(79, 24);
    require(frame.contains("Listen address") && frame.contains("Agent socket") && frame.contains("Save settings"),
        "Advanced fields must remain local, accessible and accompanied by the save action.");
    click(connection, "Record Play packets", 79, 24);
    frame = connection.render(79, 24);
    require(frame.contains("Output file (manual)") && frame.contains("Payload") && frame.contains("Direction") && starts == 0,
        "Capture options must be progressively exposed without starting recording or networking.");
}

void test_capture_controls_and_setup_modes() {
    Directory directory;
    const auto file = directory.root / "capture-settings.json";
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings.capture_enabled = true;
    access.settings.capture_path = "recording.jsonl";
    access.snapshot = [&] { return snapshot; };
    unsigned starts = 0;
    access.start = [&](const auto&) -> expected<void, string> {
        ++starts;
        return {};
    };
    access.stop = [] {};
    access.save = [&](const auto& settings) { return save_proxy_settings(file, settings); };
    TuiConnection connection(access);
    connection.configure();
    auto frame = connection.render(119, 40);
    require(frame.contains("Output file (manual)") && !frame.contains("Metadata only") && !frame.contains("Packet IDs"),
        "Basic capture settings must expose the chosen output file and hide advanced options.");
    click(connection, "Show advanced settings", 119, 40);
    click(connection, "Metadata only", 119, 40);
    click(connection, "To client", 119, 40);
    connection.escape("\x1b[D");
    click(connection, "Save settings", 119, 40);
    auto saved = load_proxy_settings(file);
    require(saved && saved->capture_payload == "metadata" && saved->capture_direction == "c2s" && saved->capture_path == "recording.jsonl" && starts == 0,
        "Compact capture controls must support mouse and keyboard selection and persist the existing values without recording.");
    for (const size_t width : {79, 119, 159}) {
        frame = connection.render(width, 40);
        require(frame.contains("Metadata only") && frame.contains("To server") && !frame.contains("╭"),
            "Capture choices must stay visible without dropdown boxes at supported widths.");
    }
    click(connection, "Show advanced settings", 119, 40);
    require(!connection.render(119, 40).contains("Metadata only"), "Unchecking advanced must hide capture options without resetting them.");
    connection.home();
    connection.key('?');
    frame = connection.render(119, 28);
    require(frame.contains("No Java agent") && !frame.contains("-javaagent:") && frame.contains("Configure server") && frame.contains("Start"),
        "Relay setup must expose direct actions without irrelevant agent instructions.");
    click(connection, "Configure server", 119, 28);
    require(connection.render(119, 28).contains("Server address"), "Setup Configure must open the existing Settings inputs.");
    access.settings.mode = "offline-intercept";
    TuiConnection offline(access);
    offline.key('?');
    require(offline.render(119, 28).contains("offline login") && !offline.render(119, 28).contains("-javaagent:"),
        "Offline inspection setup must explain its real server prerequisite without an agent.");
    offline.key('\t');
    offline.key('\t');
    offline.key('\r');
    require(offline.render(119, 28).contains("Server address"), "Keyboard focus must reach the setup Configure action.");
}

void test_workbench_server_identity() {
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings.server_address = "edited.example.net";
    access.snapshot = [&] {
        return snapshot;
    };
    access.start = [](const ProxySettings&) -> expected<void, string> {
        return {};
    };
    access.stop = [] {};
    TuiConnection connection(access);
    snapshot.listen = "127.0.0.1:25566";
    for (const auto* server : {"play.example.net:25565", "[2001:db8::1]:25570"}) {
        snapshot.server = server;
        for (const size_t width : {79, 119, 159}) {
            snapshot.state = ProxyConnectionState::Starting;
            connection.refresh();
            auto header = connection.render_navigation(width);
            require(header.contains("STARTING") && header.contains(server), "Startup must identify the applied server before a client connects.");
            snapshot.state = ProxyConnectionState::Listening;
            connection.refresh();
            header = connection.render_navigation(width);
            require(header.contains("LISTENING") && header.contains(server) && !header.contains(snapshot.listen) && !header.contains("edited.example.net"),
                "Workbench must retain the applied server endpoint rather than local or edited addresses.");
            connection.home();
            auto home = connection.render(width, 28);
            require(home.contains("Join from Minecraft") && home.contains(snapshot.listen) && home.contains("waiting for Minecraft"),
                "Home must distinguish the local join address and waiting listener from the investigated server.");
            m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
            connection.refresh(session, 1);
            home = connection.render(width, 28);
            require(home.contains(" | Play") && !home.contains("waiting for Minecraft"), "Observed Play must replace the waiting state.");
            connection.key('?');
            const auto help = connection.render(width, 28);
            require(help.contains("Direct Connection") && help.contains(snapshot.listen) && help.contains(server),
                "Setup help must show both the actual server and local Direct Connection address.");
        }
    }
    snapshot.server = "a-very-long-minecraft-server-name.example.net:25565";
    connection.refresh();
    require(connection.render_navigation(79).contains("LISTENING"), "A long server name must not hide essential listener status on narrow terminals.");
    snapshot = {};
    connection.refresh();
    require(connection.render_navigation(79).contains("STOPPED"), "Stopping must clear the running status.");
}

}

int main() {
    ftxui::Terminal::SetColorSupport(ftxui::Terminal::Palette16);
    test_settings_validation();
    test_settings_files();
    test_connection_keyboard_and_paste();
    test_first_connection_help();
    test_workbench_server_identity();
    test_navigation_and_mouse();
    test_settings_controls_and_lifecycle();
    test_home_session_states_and_layouts();
    test_compact_mode_selection();
    test_capture_controls_and_setup_modes();
}
