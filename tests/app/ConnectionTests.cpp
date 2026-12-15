// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "platform/Files.hpp"
#include "app/ProxySettings.hpp"
#include "app/ConnectionService.hpp"
#include "ui/workspaces/TuiConnection.hpp"
#include "ui/TuiWorkspace.hpp"
#include "ui/TuiTestSupport.hpp"

#include <nlohmann/json.hpp>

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
using m1tmc::test::screen_lines;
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

class LogService : public m1tmc::ConnectionService {
public:
    m1tmc::PlayLogMode log_mode() const {
        return options.play_log;
    }
};

void test_settings_validation() {
    const auto defaults = default_proxy_settings();

    require(defaults.listen_address == "127.0.0.1" && defaults.listen_port.empty(), "A new setup must choose the local port automatically on loopback.");
    require(!parse_proxy_settings(default_proxy_settings()), "A new user must choose a server before starting.");

    auto settings = relay_settings();
    const auto relay = parse_proxy_settings(settings);

    require(
        relay &&
        relay->tui &&
        relay->mode == ProxyMode::Relay &&
        relay->automatic_listen_port &&
        relay->listen.port() == 25565 &&
        !relay->agent_socket,
        "Relay settings must use the shared CLI parser and ignore an unused agent socket."
    );

    settings.server_port = "65536";

    require(!parse_proxy_settings(settings), "Settings must reject out-of-range ports before networking.");

    settings.server_port = "25565";
    settings.listen_address = "localhost";

    require(!parse_proxy_settings(settings), "The local listener must use a numeric IP address.");

    settings.listen_address = "127.0.0.1";

    for (const auto* host : {"https://mc.example.net", "mc.example.net/path", "mc.example.net ", "[::1", "[::1]junk", "[localhost]",
             "mc.example.net:", "mc.example.net:0", "[::1]:65536"}) {
        settings.server_address = host;
        require(!parse_proxy_settings(settings), "Settings must reject malformed destinations before DNS lookup: " + string(host));
    }

    for (const auto* host : {"localhost", "mc.example.net", "127.0.0.1", "::1", "2001:db8::1", "::ffff:192.0.2.1", "fe80::1%3"}) {
        settings.server_address = host;
        const auto valid = parse_proxy_settings(settings);

        require(
            valid &&
            valid->target_host == settings.server_address &&
            valid->target_port == 25565,
            "Hostnames, IPv4 and bare IPv6 addresses must preserve the separately supplied server port."
        );
    }

    settings.server_port = "25571";
    for (const auto& [address, host] : {std::pair{"mc.example.net:25570", "mc.example.net"}, {"127.0.0.1:25570", "127.0.0.1"}, {"[fe80::1%3]:25570", "fe80::1%3"}}) {
        settings.server_address = address;
        const auto parsed = parse_proxy_settings(settings);

        require(parsed && parsed->target_host == host && parsed->target_port == 25570, "An inline port must take precedence over the saved fallback.");
    }

    settings.server_address = "[::1]";
    const auto bracketed = parse_proxy_settings(settings);
    require(bracketed && bracketed->target_host == "::1" && bracketed->target_port == 25571, "Bracketed IPv6 without a port must keep the saved fallback.");

    settings.server_address = "localhost";
    settings.mode = "agent-intercept";
    settings.agent_socket.clear();

    const auto socket = m1tmc::default_agent_socket();
    const auto automatic_socket = parse_proxy_settings(settings);
    require(
        socket.empty() ? (!automatic_socket && automatic_socket.error().contains("-Dm1tmc.agent.socket")) : (automatic_socket && automatic_socket->agent_socket == socket),
        "Interactive setup must use the platform socket default when no override is saved."
    );

    settings.mode = "relay";
    settings.capture_enabled = true;

    require(!parse_proxy_settings(settings), "Enabled capture must require an output path.");

    settings.capture_path = "capture with spaces.jsonl";
    settings.capture_direction = "c2s";
    settings.capture_packets = "0x34,10";
    settings.capture_maximum_bytes = "0";
    const auto capture = parse_proxy_settings(settings);

    require(
        capture &&
        capture->capture_path->string() == settings.capture_path &&
        capture->capture.maximum_bytes == 0 &&
        capture->capture.packet_ids.size() == 2,
        "Settings must preserve capture paths, filters and unlimited output without separate parsing rules."
    );

    settings.server_address = "localhost\x1b[31m";

    require(!parse_proxy_settings(settings), "Control characters must not enter terminal settings or connection labels.");
}

void test_saved_logging_at_start() {
    LogService service;
    auto settings = relay_settings();
    settings.server_address = "127.0.0.1";
    settings.play_log = "important";

    require(service.begin_start(settings).has_value() && service.log_mode() == m1tmc::PlayLogMode::Important, "Interactive startup must use the saved logging choice without waiting for the network.");

    service.stop_proxy();

    require(service.begin_start(settings, m1tmc::PlayLogMode::None).has_value() && service.log_mode() == m1tmc::PlayLogMode::None, "Explicit logging overrides used by other clients must retain their behavior.");

    service.stop_proxy();
}

void test_settings_files() {
    Directory directory;
    const auto file = directory.root / "config" / "settings.json";
    const auto missing = load_proxy_settings(file);

    require(
        missing &&
        missing->server_address.empty() &&
        missing->play_log == "important",
        "Missing settings must open a fresh setup without creating a file."
    );
    require(!std::filesystem::exists(file), "Loading defaults must not write settings.");

    auto settings = relay_settings();
    settings.capture_enabled = true;
    settings.capture_path = "records/session with spaces.jsonl";
    settings.listen_port = "25566";
    settings.play_log = "important";

    require(save_proxy_settings(file, settings).has_value(), "Saving valid settings must create the user settings directory.");

    const auto loaded = load_proxy_settings(file);

    require(
        loaded &&
        loaded->mode == settings.mode &&
        loaded->capture_enabled &&
        loaded->capture_path == settings.capture_path,
        "Settings must survive a save/load round trip."
    );
    require(loaded->play_log == "important" && parse_proxy_settings(*loaded)->play_log == m1tmc::PlayLogMode::Important, "Saved logging choices must reach connection options without the CLI TUI override.");
    require(loaded->listen_port == "25566", "A saved custom listener port must survive a change to application defaults.");

    settings.server_port = "0";

    require(!save_proxy_settings(file, settings), "Invalid settings must not replace the previous valid file.");

    const auto retained = load_proxy_settings(file);

    require(retained && retained->server_port == "25565", "A rejected save must preserve previous settings.");

    settings.server_port = "25565";
    settings.server_address = "another-server";

    require(save_proxy_settings(file, settings).has_value(), "A valid update must replace the settings atomically.");
    require(load_proxy_settings(file)->server_address == "another-server", "The updated settings must be readable immediately.");

    auto legacy = nlohmann::json::parse(std::ifstream(file));
    legacy.erase("play_log");
    legacy["server_port"] = "25570";
    legacy["listen_port"] = "25565";
    std::ofstream(file) << legacy.dump();

    const auto migrated = load_proxy_settings(file);
    require(migrated && migrated->play_log == "important", "Settings without an explicit logging preference must use the operational default.");
    const auto legacy_options = parse_proxy_settings(*migrated);
    require(
        legacy_options &&
        legacy_options->target_port == 25570 &&
        legacy_options->listen.port() == 25565 &&
        !legacy_options->automatic_listen_port,
        "Legacy settings must preserve separate destination ports and explicit local ports even at the default number."
    );

    legacy["play_log"] = "all";
    std::ofstream(file) << legacy.dump();

    require(load_proxy_settings(file)->play_log == "all", "Explicit all-packet preferences must survive the default change.");

    legacy["play_log"] = "verbose";
    std::ofstream(file) << legacy.dump();

    require(!load_proxy_settings(file), "Unknown logging choices must be rejected through the shared option parser.");
    require(save_proxy_settings(file, settings).has_value(), "The fixture must recover with a valid configuration.");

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

void click(TuiConnection& connection, string_view label, size_t columns = 119, size_t rows = 28) {
    const auto frame = connection.render(columns, rows);
    const string button_label = "[" + string(label) + "]";
    auto pressed = mouse_at(frame, frame.contains(button_label) ? button_label : label, 0);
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

void replace_focused_input(TuiConnection& connection, string_view value) {
    connection.key(21);

    for (const unsigned char character : value) {
        connection.key(character);
    }
}

void test_connection_keyboard_and_paste() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    unsigned stops = 0;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings_path = "/settings.json";
    access.snapshot = [&snapshot] { return snapshot; };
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
    unsigned scripts = 0;
    TuiConnection connection(access, {}, [&] { ++scripts; });
    const auto home = connection.render(100, 28);

    require(home.contains("Home") && home.contains("F6 Scripts"), "Home must offer Scripts before opening a listener.");

    connection.escape("\x1b[17~");
    connection.refresh();

    require(connection.workspace_visible() && scripts == 1 && starts == 0, "F6 must open the script workspace without starting a connection.");
    connection.home();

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

    require(compact.contains("Settings") && compact.contains("Advanced") && !compact.contains("Local port"), "A compact setup must keep local port controls under Advanced.");
    require(connection.render(40, 10).contains("Resize"), "Undersized terminals must show an actionable size message.");
}

void test_first_connection_help() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [&snapshot] { return snapshot; };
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

    require(
        home.contains("Not configured") &&
        home.contains("Configure") &&
        home.contains("Setup help"),
        "A fresh Home must make setup and its help discoverable at 80x24."
    );

    connection.key('?');
    const auto help = connection.render(79, 24);

    require(
        help.contains("-javaagent:") &&
        help.contains("Direct Connection") &&
        help.contains("Shown when listening"),
        "Setup help must show the agent argument and say when a join address is available."
    );
    require(
        help.contains("README.md") &&
        help.contains("Configure server") &&
        help.contains("3  Start"),
        "The complete basic guide must fit the supported terminal size."
    );
    require(starts == 0, "Reading setup help must never start networking.");

    for (const size_t width : {79, 119, 159}) {
        const auto frame = connection.render(width, 24);

        require(
            frame.contains("1  Configure") &&
            frame.contains("2  Prepare") &&
            frame.contains("3  Start") &&
            frame.contains("-javaagent:"),
            "Setup must retain the three steps and exact agent argument at supported widths."
        );
    }

    connection.key(27);

    require(
        connection.render(79, 24).contains("Home | Minecraft") &&
        connection.render(79, 24).contains("Not configured") &&
        starts == 0,
        "Escape must return from setup help to an unconfigured Home without starting networking."
    );

    snapshot.state = ProxyConnectionState::Listening;
    snapshot.listen = "127.0.0.1:25566";
    snapshot.server = "play.example.net:25565";
    connection.refresh();
    const auto navigation = connection.render_navigation(79);

    require(
        navigation.contains("LISTENING") &&
        navigation.contains(snapshot.server) &&
        !navigation.contains(snapshot.listen),
        "The Workbench header must show the upstream server instead of the local join address."
    );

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

void test_navigation_and_mouse() {
    ProxyConnectionSnapshot snapshot;
    unsigned starts = 0;
    unsigned stops = 0;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.snapshot = [&snapshot] { return snapshot; };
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

    require(
        first_row.contains("Home") &&
        first_row.contains("Settings") &&
        first_row.contains("Workbench"),
        "Navigation must share the top row instead of occupying a sidebar."
    );

    connection.escape(mouse_at(initial, "Workbench", 0));

    require(connection.render(100, 28) == initial, "Unavailable Workbench must remain visible without accepting clicks or focus.");

    connection.escape(mouse_at(initial, "Configure", 35));

    require(connection.render(100, 28) != initial && starts == 0, "Pointer movement must highlight an unfocused button without activating it.");

    connection.escape("\x1b[<35;100;28M");

    require(connection.render(100, 28) == initial, "Hover highlighting must clear when the pointer leaves the button.");

    connection.escape(mouse_at(initial, "[Start connection]", 32));

    require(starts == 0, "Moving with the left button down must not activate Start.");

    const auto start_press = mouse_at(initial, "[Start connection]", 0);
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
    access.snapshot = [&snapshot] { return snapshot; };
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
    click(connection, "Check");
    auto frame = connection.render(119, 28);

    require(
        frame.contains("Invalid") &&
        frame.contains("hostname or IP address") &&
        starts == 0 &&
        saves == 0,
        "Check must reuse the parser without starting or saving, and display its host diagnostic."
    );

    click(connection, "Save settings");

    require(saves == 0 && !std::filesystem::exists(file), "Invalid settings must not reach persistence.");

    replace_host(connection, "mc.example.net:0");
    click(connection, "Check");

    require(connection.render(119, 28).contains("Server port must be an integer"), "Port validation must retain the shared diagnostic.");

    replace_host(connection, "mc.example.net");

    click(connection, "Check");

    require(
        connection.render(119, 28).contains("Not saved | Valid") &&
        starts == 0 &&
        saves == 0,
        "Checking valid configuration must not imply it was saved or applied."
    );

    click(connection, "Save settings");

    require(
        saves == 1 &&
        load_proxy_settings(file)->server_address == "mc.example.net" &&
        connection.render(119, 28).contains("Saved | Valid"),
        "Save must persist through the existing format and show the confirmed saved state."
    );

    connection.home();
    click(connection, "Start");

    require(
        starts == 1 &&
        started.server_address == "mc.example.net" &&
        !connection.workspace_visible(),
        "Home Start must use the reviewed values and wait for Listening."
    );

    snapshot.state = ProxyConnectionState::Listening;
    connection.refresh();

    require(connection.workspace_visible(), "A successful start must preserve automatic Workbench entry.");

    replace_host(connection, "next.example.net");
    frame = connection.render(119, 28);

    require(frame.contains("Unsaved changes") && frame.contains("Stop and start the connection to apply"), "Edited settings must be distinct from the active proxy configuration.");

    fail_save = true;
    click(connection, "Save settings");

    require(
        connection.render(119, 28).contains("Unsaved changes") &&
        load_proxy_settings(file)->server_address == "mc.example.net" &&
        starts == 1,
        "A failed save must preserve both the saved configuration and the running proxy."
    );

    fail_save = false;
    click(connection, "Save settings");

    require(
        starts == 1 &&
        snapshot.server == "mc.example.net:25565" &&
        connection.render(119, 28).contains("Stop and start the connection"),
        "Saving while listening must not restart or reconfigure the running proxy."
    );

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
    access.snapshot = [&snapshot] { return snapshot; };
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

    require(!connection.render(79, 24).contains("[F12 Stop connection]") && stops == 0, "Stopped Home must offer Start without a redundant Stop action.");

    connection.configure();

    for (const size_t width : {59, 79, 119, 159}) {
        const auto frame = connection.render(width, 24);

        require(
            frame.contains("Online inspection") &&
            frame.contains("Relay") &&
            frame.contains("Offline-mode inspection"),
            "All three modes must remain visible without expanding a dropdown."
        );
    }

    click(connection, "Offline-mode inspection");

    require(connection.render(119, 28).contains("(*) Offline-mode inspection"), "The selected radio option must remain visibly marked.");

    click(connection, "Save settings");

    require(load_proxy_settings(file)->mode == "offline-intercept", "Mouse mode selection must persist the existing configuration value.");

    connection.configure();
    connection.key('\t');
    connection.escape("\x1b[H");
    connection.escape("\x1b[B");
    connection.key('\r');
    click(connection, "Save settings");

    require(load_proxy_settings(file)->mode == "relay" && starts == 0, "Keyboard selection must persist Relay without starting the proxy.");

    snapshot.state = ProxyConnectionState::Starting;
    connection.refresh();

    require(!connection.render(79, 24).contains("[Start connection]") && connection.render(79, 24).contains("Save settings"), "Settings must keep configuration editable during startup and leave Start on Home.");
    require(starts == 0, "Opening and editing settings during startup must not execute anything.");

    connection.home();

    require(
        starts == 0 &&
        !connection.render(79, 24).contains("[Start connection]") &&
        connection.render(79, 24).contains("[F12 Stop connection]"),
        "Starting Home must offer Stop without an unavailable Start action."
    );

    snapshot.state = ProxyConnectionState::Listening;
    snapshot.listen = "127.0.0.1:25565";
    snapshot.message = "Proxy listening. Connect Minecraft to " + snapshot.listen + '.';
    connection.refresh();

    require(!connection.render(79, 24).contains("Proxy listening. Connect Minecraft"), "Listening feedback must use the state and address overview without a repeated footer.");

    click(connection, "Stop");

    require(
        stops == 1 &&
        connection.render(79, 24).contains("[Start connection]") &&
        !connection.render(79, 24).contains("[F12 Stop connection]"),
        "Explicit Stop must restore Start and remove the irrelevant Stop action."
    );
}

void test_home_session_states_and_layouts() {
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [&snapshot] { return snapshot; };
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

        require(
            frame.contains("Server address") &&
            frame.contains("Not configured") &&
            frame.contains("Configure") &&
            frame.contains("Setup help"),
            "Fresh Home must expose the missing server and direct setup actions at every supported width."
        );
        require(
            frame.contains("F10 Home") &&
            frame.contains("F11 Settings") &&
            !frame.contains("F12 Stop"),
            "Navigation shortcuts must be visible on their controls, with no available Stop while stopped."
        );

        if (width >= 110) {
            require(std::ranges::any_of(screen_lines(frame), [](const auto& row) { return row.contains("Connection") && row.contains("Session"); }), "Wide Home layouts must place connection and session summaries alongside each other.");
            require(std::ranges::any_of(screen_lines(frame), [](const auto& row) { return row.contains("Configure") && row.contains("Open capture"); }), "Wide Home layouts must use horizontal space for primary and supporting actions.");
        }

        click(connection, "Start disabled", width, 24);

        require(starts == 0, "A fresh setup must not expose an enabled Start action before a server is entered.");

        snapshot.state = ProxyConnectionState::Listening;
        snapshot.listen = "127.0.0.1:25566";
        connection.refresh();
        frame = connection.render(width, 24);

        require(
            frame.contains("F12 Stop") &&
            frame.contains("Waiting for Minecraft") &&
            !frame.contains("No client connected") &&
            frame.contains(snapshot.listen),
            "Listening must not claim a Minecraft Play session."
        );

        m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Login, 772, true, false};
        connection.refresh(session, 1);
        frame = connection.render(width, 24);

        require(frame.contains("Login") && !frame.contains(" | Play"), "A logging-in Minecraft client must remain distinct from Play.");

        session.state = m1tmc::ProtocolState::Play;
        session.ready = true;
        connection.refresh(session, 1);

        require(connection.render(width, 24).contains(" | Play"), "Home must use actual session state to report Play.");

        connection.refresh({}, 2);

        const auto unselected = connection.render(width, 24);
        require(unselected.contains("2 clients connected") && unselected.contains("Tab in Workbench"), "Multiple unselected clients must not be presented as one invented selected session.");

        connection.stop();
    }

    snapshot.state = ProxyConnectionState::Listening;
    m1tmc::SessionSnapshot selected{7, m1tmc::ProtocolState::Play, 772, true, true};
    connection.refresh(selected, 2);
    const auto multiple = connection.render(119, 28);

    require(
        multiple.contains("2 clients connected") &&
        multiple.contains("Active connections") &&
        multiple.contains(" | Play"),
        "Home must show the total client count alongside the selected session's actual Play phase."
    );

    connection.stop();
    connection.configure();
    auto frame = connection.render(79, 24);

    require(
        frame.contains("Connection") &&
        frame.contains("Capture") &&
        frame.contains("Appearance") &&
        frame.contains("Logging") &&
        frame.contains("Save settings"),
        "Settings must expose meaningful categories with pinned actions."
    );
    require(
        frame.contains("Advanced") &&
        frame.contains("Server address") &&
        !frame.contains("Listen address") &&
        !frame.contains("Agent socket"),
        "Routine connection settings must keep the overrides in the Advanced category."
    );

    click(connection, "Advanced", 79, 24);
    frame = connection.render(79, 28);
    require(
        frame.contains("Listen address") && frame.contains("Local port") && frame.contains("Agent socket"),
        "Advanced must expose the listener and agent overrides."
    );

    click(connection, "Capture", 79, 24);
    click(connection, "Record packets", 79, 24);
    frame = connection.render(79, 24);

    require(
        frame.contains("Output file") &&
        frame.contains("Payload") &&
        frame.contains("Direction") &&
        starts == 0,
        "Capture options must be directly editable without starting recording or networking."
    );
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
    access.save = [&](const auto& settings) {
        return save_proxy_settings(file, settings);
    };
    TuiConnection connection(access);
    connection.configure();
    click(connection, "Capture", 119, 40);
    auto frame = connection.render(119, 40);

    require(
        frame.contains("Output file") &&
        frame.contains("Metadata only") &&
        frame.contains("Packet IDs"),
        "Capture settings must expose the file, payload and filters together."
    );

    click(connection, "Metadata only", 119, 40);
    click(connection, "To client", 119, 40);
    connection.escape("\x1b[A");
    connection.key('\r');
    click(connection, "Save settings", 119, 40);
    auto saved = load_proxy_settings(file);

    require(
        saved &&
        saved->capture_payload == "metadata" &&
        saved->capture_direction == "c2s" &&
        saved->capture_path == "recording.jsonl" &&
        starts == 0,
        "Compact capture controls must support mouse and keyboard selection and persist the existing values without recording."
    );

    for (const size_t width : {79, 119, 159}) {
        frame = connection.render(width, 40);

        require(
            frame.contains("Metadata only") &&
            frame.contains("To server") &&
            !frame.contains("╭"),
            "Capture choices must stay visible without dropdown boxes at supported widths."
        );
    }

    click(connection, "Connection", 119, 40);

    require(!connection.render(119, 40).contains("Metadata only"), "Changing category must hide unrelated controls without resetting them.");

    click(connection, "Capture", 119, 40);

    require(connection.render(119, 40).contains("(*) Metadata only"), "Returning to Capture must preserve its selection.");

    connection.home();
    connection.key('?');
    frame = connection.render(119, 28);

    require(
        frame.contains("without a Java agent") &&
        !frame.contains("-javaagent:") &&
        frame.contains("Configure server") &&
        frame.contains("Start"),
        "Relay setup must expose direct actions without irrelevant agent instructions."
    );

    click(connection, "Configure server", 119, 28);

    require(connection.render(119, 28).contains("Server address"), "Setup Configure must open the existing Settings inputs.");

    access.settings.mode = "offline-intercept";
    TuiConnection offline(access);
    offline.key('?');

    require(offline.render(119, 28).contains("offline-mode servers") && !offline.render(119, 28).contains("-javaagent:"), "Offline inspection setup must explain its real server prerequisite without an agent.");

    offline.key('\t');
    offline.key('\t');
    offline.key('\r');

    require(offline.render(119, 28).contains("Server address"), "Keyboard focus must reach the setup Configure action.");
}

void test_settings_discard_defaults_and_logging() {
    Directory directory;
    const auto file = directory.root / "settings.json";
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings.capture_path = "remembered.jsonl";
    access.settings.play_log = "all";
    access.settings_saved = true;
    access.snapshot = [&] { return snapshot; };
    access.stop = [&] { snapshot = {}; };
    unsigned starts = 0;
    access.start = [&](const ProxySettings&) -> expected<void, string> {
        ++starts;
        snapshot.state = ProxyConnectionState::Listening;

        return {};
    };
    access.save = [&](const ProxySettings& settings) {
        return save_proxy_settings(file, settings);
    };
    access.validate = [](const ProxySettings& settings) -> expected<void, string> {
        const auto parsed = parse_proxy_settings(settings);

        return parsed ? expected<void, string>{} : unexpected(parsed.error());
    };
    TuiConnection connection(access);
    replace_host(connection, "pending.example.net");
    click(connection, "Logging");
    click(connection, "Important packets");

    require(connection.render(119, 28).contains("Unsaved changes"), "Radio choices must mark the configuration as edited immediately.");

    click(connection, "Discard");

    require(connection.render(119, 28).contains("(*) All packets"), "Discard must restore all connection configuration edits, including other categories.");

    click(connection, "Connection");

    require(!connection.render(119, 28).contains("pending.example.net"), "Discard must restore the saved server address.");

    click(connection, "Capture");
    click(connection, "Defaults");

    require(!connection.render(119, 28).contains("Output file") && starts == 0, "Defaults must stage capture defaults without recording or starting.");

    click(connection, "Discard");
    click(connection, "Record packets");

    require(connection.render(119, 28).contains("remembered.jsonl"), "Discard must retain disabled capture options too.");

    click(connection, "Discard");
    connection.home();
    click(connection, "Start");
    connection.configure();
    click(connection, "Logging");
    click(connection, "No packet logs");
    click(connection, "Save settings");

    require(
        load_proxy_settings(file)->play_log == "none" &&
        starts == 1 &&
        connection.render(119, 28).contains("reconnect Minecraft"),
        "Saving logging while listening must preserve the listener and explain the next-Start requirement."
    );

    click(connection, "Defaults");

    require(connection.render(119, 28).contains("(*) Important packets") && load_proxy_settings(file)->play_log == "none", "Resetting a category must leave saved values untouched until Save.");

    click(connection, "Discard");

    require(connection.render(119, 28).contains("(*) No packet logs"), "Discard must undo a staged category reset.");
}

void test_settings_keyboard_categories_and_scrolling() {
    Directory directory;
    const auto file = directory.root / "settings.json";
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.snapshot = [] { return ProxyConnectionSnapshot{}; };
    access.save = [&](const ProxySettings& settings) {
        return save_proxy_settings(file, settings);
    };
    TuiConnection connection(access);
    connection.configure();
    connection.escape("\x1b[Z");
    connection.escape("\x1b[C");

    require(connection.render(79, 24).contains("Record packets") && !connection.render(79, 24).contains("Server address"), "Shift+Tab must reach category navigation, where arrows select the category without editing a field.");

    connection.key('\t');
    connection.key(' ');
    connection.key('\t');
    replace_focused_input(connection, "keyboard.jsonl");
    connection.key('\t');
    connection.escape("\x1b[B");
    connection.key('\r');
    auto frame = connection.render(59, 18);

    for (int step = 0; step < 10 && !frame.contains("Maximum bytes"); ++step) {
        connection.escape("\x1b[<65;5;10M");
        frame = connection.render(59, 18);
    }

    require(frame.contains("Maximum bytes") && frame.contains("Save settings"), "Mouse-wheel scrolling must reveal lower settings while actions stay pinned.");

    click(connection, "Save settings", 59, 18);
    const auto saved = load_proxy_settings(file);

    require(
        saved &&
        saved->capture_enabled &&
        saved->capture_path == "keyboard.jsonl" &&
        saved->capture_payload == "metadata" &&
        saved->capture_direction == "both",
        "Category focus, checkbox toggling and radio navigation must persist correctly; scrolling must not change choices."
    );

    connection.key(27);

    require(connection.render(79, 24).contains("Home | Minecraft"), "Escape must leave Settings without stopping the application.");
}

void test_settings_shared_appearance() {
    Directory directory;
    const auto file = directory.root / "workbench.json";
    m1tmc::TuiPreferences initial;
    initial.panes["packets.live"] = {65, 40};
    initial.panes["packets.catalog"] = {35, {}};

    require(m1tmc::save_tui_preferences(file, initial).has_value(), "The shared preference fixture must be writable.");

    m1tmc::TerminalLog logs;
    m1tmc::TuiWorkspace workspace({}, {}, {}, {}, {}, {}, logs);
    workspace.set_preferences_file(file);
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [] { return ProxyConnectionSnapshot{}; };
    unsigned saves = 0;
    access.save = [&](const ProxySettings&) -> expected<void, string> {
        ++saves;

        return unexpected("An unconfigured server must not block appearance preferences.");
    };
    TuiConnection connection(access, workspace.preferences_access());
    connection.configure();
    click(connection, "Appearance");

    for (const size_t width : {59, 79, 119, 159}) {
        require(connection.render(width, 24).contains("Packet-family colors") && connection.render(width, 24).contains("Save settings"), "Appearance controls and actions must fit practical terminal widths.");
    }

    click(connection, "Packet-family colors");

    require(workspace.preferences_access().read().current.packet_colors && m1tmc::load_tui_preferences(file)->packet_colors, "A staged color change must affect neither the active workbench nor the saved file.");

    connection.key('\t');
    connection.key('\t');
    replace_focused_input(connection, "9");
    click(connection, "Save settings");

    require(connection.render(119, 28).contains("Width:") && workspace.preferences_access().read().current == initial, "Invalid percentages must focus the offending field and leave active preferences unchanged.");

    click(connection, "Packets: live");
    click(connection, "Repeater");

    require(connection.render(119, 28).contains("Width:") && connection.render(119, 28).contains("[Packets: live]"), "Invalid pane edits must prevent changing views and keep focus on the offending field.");

    replace_focused_input(connection, "70");
    connection.key('\t');
    replace_focused_input(connection, "auto");
    connection.key(27);
    connection.configure();
    click(connection, "Appearance");

    require(connection.render(119, 28).contains("70"), "Leaving Settings must preserve staged pane edits until explicit Save or Discard.");

    click(connection, "Save settings");
    auto saved = m1tmc::load_tui_preferences(file);

    require(
        saved &&
        !saved->packet_colors &&
        saved->panes.at("packets.live").width_percent == 70 &&
        !saved->panes.at("packets.live").height_percent &&
        saved->panes.at("packets.catalog") == initial.panes.at("packets.catalog") &&
        workspace.preferences_access().read().current == *saved &&
        saves == 0,
        "Appearance must save independently of first-run connection setup and immediately update the authoritative workbench preferences."
    );
    require(connection.render(119, 28).contains("Saved | Active"), "Appearance must distinguish a successful save and application from staged edits.");

    click(connection, "Packet-family colors");

    require(connection.render(119, 28).contains("Unsaved changes") && !connection.render(119, 28).contains("Appearance saved and active."), "Further edits must clear stale save feedback and show their current persistence state.");

    click(connection, "Packet-family colors");
    click(connection, "Packets: live");
    click(connection, "Repeater");
    connection.key('\t');
    replace_focused_input(connection, "60");
    click(connection, "Repeater");
    connection.escape("\x1b[B");
    connection.key('\r');

    require(connection.render(119, 28).contains("[Interception]"), "Pane selection must support keyboard navigation from a mouse-selected view.");

    click(connection, "Save settings");
    saved = m1tmc::load_tui_preferences(file);

    require(saved->panes.at("repeater").width_percent == 60 && saved->panes.at("packets.live").width_percent == 70, "Switching pane views must retain independent staged proportions until Save.");

    click(connection, "Interception");
    connection.escape("\x1b[H");
    connection.key('\r');
    click(connection, "Defaults");

    require(workspace.preferences_access().read().current == *saved, "Appearance defaults must remain staged.");

    click(connection, "Discard");

    require(connection.render(119, 28).contains("70"), "Discard must reload actual current preferences, including pane sizes.");

    connection.home();
    auto contextual = *saved;
    contextual.packet_colors = true;
    contextual.panes["packets.live"].width_percent = 55;

    require(workspace.preferences_access().save(contextual).has_value(), "The workbench fixture must accept contextual preference changes.");

    connection.configure();
    click(connection, "Appearance");

    require(connection.render(119, 28).contains("55"), "Opening Settings must pick up contextual workbench changes.");

    click(connection, "Packet-family colors");
    contextual.panes["packets.catalog"].width_percent = 45;

    require(workspace.preferences_access().save(contextual).has_value(), "The conflict fixture must persist a newer contextual value.");

    click(connection, "Save settings");

    require(connection.render(119, 28).contains("preferences changed") && m1tmc::load_tui_preferences(file) == contextual, "A stale Settings draft must never overwrite newer contextual preferences.");

    click(connection, "Discard");
    click(connection, "Packet-family colors");
    std::filesystem::remove(file);
    std::filesystem::create_directory(file);
    click(connection, "Save settings");

    require(workspace.preferences_access().read().current == contextual && connection.render(119, 28).contains("Unsaved changes"), "A failed appearance save must retain the draft without claiming it was applied or saved.");

    std::filesystem::remove(file);
    click(connection, "Save settings");

    require(!workspace.preferences_access().read().current.packet_colors, "Retrying a failed appearance save must apply the retained draft.");
}

void test_settings_finishing_feedback() {
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings.capture_enabled = true;
    access.settings.capture_path = "recording.jsonl";
    access.settings_saved = true;
    access.snapshot = [] { return ProxyConnectionSnapshot{}; };
    ProxySettings saved;
    access.save = [&](const ProxySettings& settings) -> expected<void, string> {
        saved = settings;

        return {};
    };
    TuiConnection connection(access);
    connection.configure();
    auto frame = connection.render(119, 28);

    require(frame.contains("[Discard]") && frame.contains("Defaults reset this tab"), "An unchanged configuration must retain the Discard control and explain the reset scope.");

    replace_focused_input(connection, "pending.example.net");
    frame = connection.render(119, 28);

    require(
        frame.contains("Connection*") &&
        !frame.contains("Capture*") &&
        frame.contains("[Discard]"),
        "Pending markers must identify the edited category and enable Discard."
    );

    click(connection, "Capture");
    frame = connection.render(119, 28);

    require(
        frame.contains("64 MiB") &&
        frame.contains("67108864") &&
        frame.contains("Connection*"),
        "Capture must present readable sizes alongside the exact editable byte count and retain other pending markers."
    );

    click(connection, "67108864");
    replace_focused_input(connection, "67108865");

    require(connection.render(119, 28).contains("64 MiB + 1 byte"), "A byte remainder must remain exact in the readable limit.");

    click(connection, "Save settings");

    require(
        saved.capture_maximum_bytes == "67108865" &&
        saved.server_address == "pending.example.net" &&
        !connection.render(119, 28).contains("Capture*"),
        "Saving the shared configuration must preserve byte precision and clear pending markers."
    );

    click(connection, "67108865");
    replace_focused_input(connection, "0");

    require(connection.render(119, 28).contains("Unlimited"), "Zero bytes must retain its unlimited meaning.");

    click(connection, "Discard");

    require(connection.render(119, 28).contains("67108865"), "Discard must restore the exact saved byte count.");
}

void test_workbench_server_identity() {
    ProxyConnectionSnapshot snapshot;
    ProxyConnectionAccess access;
    access.settings = relay_settings();
    access.settings.server_address = "edited.example.net";
    access.snapshot = [&] { return snapshot; };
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

            require(
                header.contains("LISTENING") &&
                header.contains(server) &&
                !header.contains(snapshot.listen) &&
                !header.contains("edited.example.net"),
                "Workbench must retain the applied server endpoint rather than local or edited addresses."
            );

            connection.home();
            auto home = connection.render(width, 28);

            require(
                home.contains("Local address") &&
                home.contains(snapshot.listen) &&
                home.contains("Waiting for Minecraft"),
                "Home must distinguish the local join address and waiting listener from the investigated server."
            );

            snapshot.last_session_end = m1tmc::SessionEnd::RegistrationMissing;
            connection.refresh();
            require(connection.render(width, 28).contains("No matching agent"), "A missing registration must remain visible after disconnect.");

            m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
            connection.refresh(session, 1);
            home = connection.render(width, 28);

            require(home.contains(" | Play") && !home.contains("No matching agent"), "Observed Play must replace the previous failure.");

            session.inspecting = false;
            session.wire_encrypted = true;
            connection.refresh(session, 1);
            home = connection.render(width, 28);
            require(home.contains("Last observed") && home.contains("encrypted traffic"), "Opaque relay must distinguish the last observed phase from current traffic.");
            snapshot.last_session_end = m1tmc::SessionEnd::None;

            connection.key('?');
            const auto help = connection.render(width, 28);

            require(
                help.contains("Direct Connection") &&
                help.contains(snapshot.listen) &&
                help.contains(server),
                "Setup help must show both the actual server and local Direct Connection address."
            );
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
    return m1tmc::test::run([&] {
        ftxui::Terminal::SetColorSupport(ftxui::Terminal::Palette16);
        test_settings_validation();
        test_settings_files();
        test_saved_logging_at_start();
        test_connection_keyboard_and_paste();
        test_first_connection_help();
        test_workbench_server_identity();
        test_navigation_and_mouse();
        test_settings_controls_and_lifecycle();
        test_home_session_states_and_layouts();
        test_compact_mode_selection();
        test_capture_controls_and_setup_modes();
        test_settings_discard_defaults_and_logging();
        test_settings_shared_appearance();
        test_settings_keyboard_categories_and_scrolling();
        test_settings_finishing_feedback();
        return 0;
    });
}
