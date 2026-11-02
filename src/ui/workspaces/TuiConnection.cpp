// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiConnection.hpp"

#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/components/TuiLayout.hpp"
#include "platform/Files.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace m1tmc {

using ftxui::bold;
using ftxui::underlined;
using ftxui::Button;
using ftxui::CatchEvent;
using ftxui::Checkbox;
using ftxui::color;
using ftxui::Component;
using ftxui::dim;
using ftxui::Menu;
using ftxui::MenuOption;
using ftxui::Radiobox;
using ftxui::RadioboxOption;
using ftxui::Element;
using ftxui::Elements;
using ftxui::EntryState;
using ftxui::Event;
using ftxui::filler;
using ftxui::flex;
using ftxui::hbox;
using ftxui::Input;
using ftxui::InputOption;
using ftxui::Maybe;
using ftxui::Mouse;
using ftxui::paragraph;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::size;
using ftxui::text;
using ftxui::vbox;
using ftxui::yframe;
using ftxui::Container::Horizontal;
using ftxui::Container::Vertical;
using ftxui::Dimension::Fixed;
using std::array;
using std::make_shared;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

constexpr int LABEL_COLUMNS = 20;
constexpr size_t MINIMUM_CONNECTION_COLUMNS = 60;
constexpr size_t MINIMUM_CONNECTION_ROWS = 18;
constexpr size_t MAXIMUM_INPUT_CHARACTERS = 4096;

Element field(string label, const Component& component) {
    auto name = text(move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) |
        color(tui_tone_color(component->Focused() ? TuiTone::Accent : TuiTone::Muted));
    auto contents = component->Render() | color(tui_tone_color(TuiTone::Data)) | flex;
    if (component->Focused()) {
        name = name | bold;
        contents = contents | underlined;
    }
    return hbox({name, contents});
}

Element value(string label, string contents, TuiTone tone = TuiTone::Data) {
    auto name = text(move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | color(tui_tone_color(TuiTone::Muted));
    auto contents_view = paragraph(terminal_text(contents, MAXIMUM_INPUT_CHARACTERS)) | color(tui_tone_color(tone)) | flex;
    return hbox({name, contents_view});
}

Element group(string label) {
    return text(move(label)) | bold | color(tui_tone_color(TuiTone::Type));
}

Component unavailable(string label) {
    return Renderer([label = move(label)] { return text(" " + label + " ") | color(tui_tone_color(TuiTone::Muted)) | dim; });
}

bool same_settings(const ProxySettings& left, const ProxySettings& right) {
    return left.server_address == right.server_address && left.server_port == right.server_port && left.listen_address == right.listen_address &&
        left.listen_port == right.listen_port && left.mode == right.mode && left.agent_socket == right.agent_socket &&
        left.capture_enabled == right.capture_enabled && left.capture_path == right.capture_path && left.capture_payload == right.capture_payload &&
        left.capture_direction == right.capture_direction && left.capture_packets == right.capture_packets &&
        left.capture_maximum_bytes == right.capture_maximum_bytes;
}

string endpoint(const string& host, const string& port) {
    return (host.find(':') == string::npos ? host : '[' + host + ']') + ':' + port;
}

string mode_label(string_view mode) {
    if (mode == "relay") {
        return "Forward only | encrypted Play stays opaque";
    }
    if (mode == "offline-intercept") {
        return "Inspection | offline servers only";
    }
    return "Inspection | Java agent for encrypted Play";
}

}

TuiConnection::TuiConnection(ProxyConnectionAccess access) : access(move(access)), settings(this->access.settings), notice(this->access.message) {
    captures = std::make_unique<TuiCaptureFiles>(CaptureInspectionOptions{}, true);
    notice_error = !notice.empty();
    if (this->access.settings_saved) {
        saved_settings = settings;
        checked_settings = settings;
    }
    if (settings.mode == "relay") {
        mode = Relay;
    } else if (settings.mode == "offline-intercept") {
        mode = OfflineIntercept;
    }
    if (settings.capture_payload == "metadata") {
        payload = MetadataOnly;
    }
    if (settings.capture_direction == "c2s") {
        direction = ClientToServer;
    } else if (settings.capture_direction == "s2c") {
        direction = ServerToClient;
    }
    build_components();
    refresh();
}

TuiConnection::~TuiConnection() = default;

Component TuiConnection::input(string& contents, string placeholder) {
    auto style = InputOption::Default();
    style.multiline = false;
    auto component = Input(&contents, move(placeholder), style);
    auto state = make_shared<TuiTextInput>();
    input_states.push_back(state);
    auto control = CatchEvent(component, [this, &contents, component, state](Event event) { return input_event(component, contents, *state, event); });
    inputs.push_back(control);
    return control;
}

bool TuiConnection::input_event(const Component& component, string& contents, TuiTextInput& state, Event event) {
    if (event == Event::Special(string(1, TERMINAL_KEY_CLEAR))) {
        contents.clear();
        state.reset();
        notice.clear();
        notice_error = false;
        return true;
    }
    if (event == Event::Backspace && !state.ready() && !state.failed()) {
        state.reset();
        return true;
    }
    if (!event.is_character()) {
        return false;
    }
    for (const unsigned char value : event.character()) {
        const auto decoded = state.character(value);
        if (decoded.size() > MAXIMUM_INPUT_CHARACTERS - min(contents.size(), MAXIMUM_INPUT_CHARACTERS)) {
            state.reject_overflow();
        } else if (!decoded.empty()) {
            component->OnEvent(Event::Character(decoded));
        }
    }
    if (state.failed()) {
        notice = state.error();
        notice_error = true;
    }
    return true;
}

bool TuiConnection::inputs_ready() {
    for (size_t index = 0; index < input_states.size(); ++index) {
        if (!input_states[index]->ready()) {
            notice = input_states[index]->error();
            notice_error = true;
            configure();
            inputs[index]->TakeFocus();
            return false;
        }
    }
    return true;
}

Component TuiConnection::navigation_button(string label, Page destination) {
    auto style = tui_button_style();
    style.transform = [this, destination](const EntryState& state) {
        return tui_button_label(state, page == destination);
    };
    return Button(move(label), [this, destination] { select_page(destination); }, style);
}

void TuiConnection::build_navigation() {
    home_button = navigation_button("Home", Page::Home);
    navigation_settings_button = navigation_button("Settings", Page::Settings);
    workbench_button = navigation_button("Workbench", Page::Workbench);
    auto disabled_workbench = Renderer([] { return text(" Workbench ") | dim; });
    auto enabled_workbench = Maybe(workbench_button, [this] { return workbench_available(); });
    auto unavailable_workbench = Maybe(disabled_workbench, [this] { return !workbench_available(); });
    navigation = Horizontal({home_button, navigation_settings_button, enabled_workbench, unavailable_workbench});
}

void TuiConnection::build_home() {
    auto action_style = tui_button_style();
    action_style.transform = [](const EntryState& state) { return tui_button_label(state, true); };
    start_button = Button("Start", [this] { start(); }, action_style);
    stop_button = Button("Stop", [this] { stop(); }, action_style);
    settings_button = Button("Configure", [this] { configure(); }, tui_button_style());
    help_button = Button("Setup help", [this] { select_page(Page::Help); }, tui_button_style());
    capture_button = Button(
        "Open capture",
        [this] {
            captures->open(settings.capture_path);
            select_page(Page::Capture);
        },
        tui_button_style());
    quit_button = Button("Quit", [this] { quit = true; }, tui_button_style());
    home_workbench_button = Button("Open Workbench", [this] { select_page(Page::Workbench); }, tui_button_style());
    const auto can_start = [this] { return current.state == ProxyConnectionState::Stopped && !settings.server_address.empty(); };
    const auto can_stop = [this] { return current.state != ProxyConnectionState::Stopped; };
    auto start_control = Maybe(start_button, can_start);
    auto stop_control = Maybe(stop_button, can_stop);
    auto disabled_start = Maybe(unavailable("Start disabled"), [can_start] { return !can_start(); });
    auto disabled_stop = Maybe(unavailable("Stop disabled"), [can_stop] { return !can_stop(); });
    auto workbench = Maybe(home_workbench_button, [this] { return workbench_available(); });
    auto disabled_workbench = Maybe(unavailable("Open Workbench"), [this] { return !workbench_available(); });
    auto primary = Horizontal({start_control, disabled_start, stop_control, disabled_stop, workbench, disabled_workbench, settings_button});
    home_controls = Vertical({primary, Horizontal({capture_button, help_button, quit_button})});
}

void TuiConnection::build_settings() {
    server_input = input(settings.server_address, "Server address, e.g. mc.example.net (no port)");
    server_port_input = input(settings.server_port, "Server port");
    listen_input = input(settings.listen_address, "Local IP address");
    listen_port_input = input(settings.listen_port, "Local port");
    agent_input = input(settings.agent_socket, "Java agent socket path");
    capture_path_input = input(settings.capture_path, "New .jsonl file path");
    packets_input = input(settings.capture_packets, "all or comma-separated packet IDs");
    limit_input = input(settings.capture_maximum_bytes, "Maximum bytes; 0 is unlimited");
    auto mode_style = RadioboxOption::Simple();
    mode_style.transform = [](const EntryState& state) {
        auto label = text(string(state.state ? "(*) " : "( ) ") + state.label) |
            color(tui_tone_color(state.state ? TuiTone::Value : TuiTone::Muted));
        if (state.focused) {
            label = label | bold | underlined | color(tui_tone_color(TuiTone::Accent));
        }
        return label;
    };
    mode_input = Radiobox(&modes, &mode, mode_style);
    auto capture_style = MenuOption::Horizontal();
    capture_style.entries_option.transform = mode_style.transform;
    payload_input = Menu(&payloads, &payload, capture_style);
    direction_input = Menu(&directions, &direction, capture_style);
    capture_input = Checkbox("Record Play packets", &settings.capture_enabled);
    advanced_input = Checkbox("Show advanced settings", &advanced);
    validate_button = Button("Check settings", [this] { validate_settings(); }, tui_button_style());
    save_button = Button("Save settings", [this] { save(); }, tui_button_style());
    auto action_style = tui_button_style();
    action_style.transform = [](const EntryState& state) { return tui_button_label(state, true); };
    apply_button = Button("Start", [this] { start(); }, action_style);
    back_button = Button("Home", [this] { home(); }, tui_button_style());

    auto capture_fields = Vertical({capture_path_input});
    auto agent_field = Maybe(agent_input, [this] { return mode == AgentIntercept; });
    auto packet_field = Maybe(packets_input, &settings.capture_enabled);
    auto limit_field = Maybe(limit_input, &settings.capture_enabled);
    auto advanced_fields = Vertical({listen_input, agent_field, Maybe(payload_input, &settings.capture_enabled),
        Maybe(direction_input, &settings.capture_enabled), packet_field, limit_field});
    auto check = Maybe(validate_button, [this] { return static_cast<bool>(access.validate); });
    auto disabled_check = Maybe(unavailable("Check settings"), [this] { return !access.validate; });
    auto apply = Maybe(apply_button, [this] { return current.state == ProxyConnectionState::Stopped; });
    auto disabled_apply = Maybe(unavailable("Start disabled"), [this] { return current.state != ProxyConnectionState::Stopped; });
    settings_actions = Horizontal({check, disabled_check, save_button, apply, disabled_apply, back_button});
    settings_controls = Vertical({server_input, server_port_input, listen_port_input, mode_input, capture_input,
        Maybe(capture_fields, &settings.capture_enabled), advanced_input, Maybe(advanced_fields, &advanced), settings_actions});
}

void TuiConnection::build_components() {
    build_navigation();
    build_home();
    build_settings();
    setup_buttons = {
        Button("Configure server", [this] { configure(); }, tui_button_style()),
        Button("Start", [this] { start(); }, tui_button_style()),
        Button("Open Workbench", [this] { select_page(Page::Workbench); }, tui_button_style()),
        Button("Home", [this] { home(); }, tui_button_style())};
    setup_controls = Horizontal({setup_buttons[0],
        Maybe(setup_buttons[1], [this] { return current.state == ProxyConnectionState::Stopped && !settings.server_address.empty(); }),
        Maybe(setup_buttons[2], [this] { return workbench_available(); }), setup_buttons[3]});
    auto setup_page = Maybe(setup_controls, [this] { return page == Page::Help; });
    auto home_page = Maybe(home_controls, [this] { return page == Page::Home; });
    auto settings_page = Maybe(settings_controls, [this] { return page == Page::Settings; });
    auto controls = Vertical({navigation, home_page, settings_page, setup_page});
    root = Renderer(controls, [this] { return screen_view(); });
}

string TuiConnection::server_endpoint() const {
    if (current.state != ProxyConnectionState::Stopped) {
        if (!current.server.empty()) {
            return current.server;
        }
        if (applied_settings) {
            return endpoint(applied_settings->server_address, applied_settings->server_port);
        }
    }
    return settings.server_address.empty() ? "Not configured" : endpoint(settings.server_address, settings.server_port);
}

Element TuiConnection::navigation_view() {
    string state = "STOPPED";
    if (current.state == ProxyConnectionState::Starting) {
        state = "STARTING";
    } else if (current.state == ProxyConnectionState::Listening) {
        state = "LISTENING";
    }
    if (current.state != ProxyConnectionState::Stopped) {
        state += " | Server: " + server_endpoint();
    }
    auto brand = text(" m1tmc ") | bold | color(tui_tone_color(TuiTone::Accent));
    TuiTone status_tone = TuiTone::Muted;
    if (current.state == ProxyConnectionState::Listening) {
        status_tone = TuiTone::Value;
    } else if (current.state == ProxyConnectionState::Starting) {
        status_tone = TuiTone::Modified;
    }
    auto status = text(state + " ") | color(tui_tone_color(status_tone)) | ftxui::flex_shrink;
    auto bar = hbox({brand, navigation->Render(), filler(), status});
    return tui_shell(vbox({bar, separator() | dim}));
}

Element TuiConnection::screen_view() {
    Element body;
    if (page == Page::Settings) {
        body = settings_view();
    } else if (page == Page::Help) {
        body = help_view();
    } else {
        body = home_view();
    }
    Elements contents{navigation_view(), body | flex};
    if (page == Page::Settings) {
        contents.push_back(separator() | dim);
        contents.push_back(settings_actions->Render());
    }
    if (!notice.empty()) {
        auto feedback = paragraph(terminal_text(notice, MAXIMUM_INPUT_CHARACTERS)) |
            color(tui_tone_color(notice_error ? TuiTone::Error : TuiTone::Value));
        if (notice_error) {
            feedback = feedback | bold;
        }
        contents.push_back(feedback);
    }
    auto shortcuts = paragraph(page == Page::Home || page == Page::Help
            ? " F10 Home  F11 Settings  F12 Stop | Tab focus  Enter select | ? Setup help"
            : " F10 Home  F11 Settings  F12 Stop | Tab focus  Enter select  Esc back") | color(tui_tone_color(TuiTone::Muted));
    contents.push_back(shortcuts);
    return tui_shell(vbox(move(contents)));
}

Element TuiConnection::home_view() {
    const bool running = current.state != ProxyConnectionState::Stopped;
    const string server = server_endpoint();
    string listen = endpoint(settings.listen_address, settings.listen_port);
    string active_mode = settings.mode;
    if (running) {
        if (!current.listen.empty()) {
            listen = current.listen;
        }
        if (!current.mode.empty()) {
            active_mode = current.mode;
        }
    }
    string capture = settings.capture_enabled ? "Configured | " + settings.capture_path : "Off";
    if (running) {
        capture = current.capture.empty() ? "Off" : current.capture;
        if (current.state == ProxyConnectionState::Starting && capture != "Off") {
            capture = "Pending | " + capture;
        }
    }
    string listener = "STOPPED";
    TuiTone listener_tone = TuiTone::Muted;
    if (current.state == ProxyConnectionState::Starting) {
        listener = "STARTING";
        listener_tone = TuiTone::Modified;
    } else if (current.state == ProxyConnectionState::Listening) {
        listener = "LISTENING | waiting for Minecraft";
        listener_tone = TuiTone::Value;
        if (connections != 0) {
            listener = "LISTENING";
        }
    }
    Elements lines{text(" Home | Minecraft protocol workstation") | bold | color(tui_tone_color(TuiTone::Accent)), separator() | dim,
        value("Minecraft server", server, TuiTone::Field),
        value("Join from Minecraft", listen, TuiTone::Accent),
        value("Mode", mode_label(active_mode), TuiTone::Type), value("Connection status", listener, listener_tone)};
    if (running && session) {
        lines.push_back(value("Minecraft session", "#" + std::to_string(session->number) + " | " + session->connection_label(),
            session->state == ProtocolState::Play ? TuiTone::Value : TuiTone::Modified));
        if (!session->inspecting) {
            lines.push_back(value("Inspection", "Forward only | encrypted traffic is opaque", TuiTone::Muted));
        }
    } else {
        lines.push_back(value("Minecraft session", running && connections != 0 ? std::to_string(connections) + " connections | select in Workbench" : "No client connected", TuiTone::Muted));
    }
    lines.push_back(value("Capture", capture, current.state == ProxyConnectionState::Listening && capture != "Off" ? TuiTone::Value : TuiTone::Muted));
    string configuration = settings_status();
    if (running && applied_settings) {
        configuration += same_settings(settings, *applied_settings) ? " | Active" : " | Restart required";
    }
    lines.push_back(value("Settings", configuration, TuiTone::Muted));
    lines.push_back(separator() | dim);
    lines.push_back(home_controls->Render());
    lines.push_back(filler());
    return vbox(move(lines)) | yframe | flex;
}

Element TuiConnection::help_view() {
    const bool running = current.state != ProxyConnectionState::Stopped;
    const auto listen = running && !current.listen.empty() ? current.listen : endpoint(settings.listen_address, settings.listen_port);
    const auto active_mode = running && !current.mode.empty() ? current.mode : settings.mode;
    const auto server = server_endpoint();
    Elements lines{text(" First connection") | bold | color(tui_tone_color(TuiTone::Accent)), separator() | dim,
        group("1  Configure the server"), value("Minecraft server", server, TuiTone::Field),
        group("2  Prepare Minecraft"), value("Connection mode", mode_label(active_mode), TuiTone::Type)};
    if (active_mode == "agent-intercept") {
        lines.push_back(value("Agent JAR", "share/m1tmc/m1tmc-agent.jar", TuiTone::Field));
        lines.push_back(text("JVM argument (use the JAR's absolute path):") | color(tui_tone_color(TuiTone::Muted)));
        lines.push_back(text("\"-javaagent:ABSOLUTE_PATH_TO/m1tmc-agent.jar\"") | color(tui_tone_color(TuiTone::Accent)));
        lines.push_back(text("Restart Minecraft; use the same OS user as m1tmc.") | color(tui_tone_color(TuiTone::Muted)));
        const auto socket = running && !current.agent_socket.empty() ? current.agent_socket : settings.agent_socket;
        if (socket.empty()) {
            lines.push_back(text("Set Agent socket in Settings > Show advanced settings.") | color(tui_tone_color(TuiTone::Error)));
        } else if (socket != default_agent_socket().string()) {
            lines.push_back(paragraph("\"-Dm1tmc.agent.socket=" + terminal_text(socket, MAXIMUM_INPUT_CHARACTERS) + "\"") | color(tui_tone_color(TuiTone::Field)));
        }
    } else {
        lines.push_back(text(active_mode == "relay" ? "No Java agent. Encrypted traffic is forwarded, not inspected." :
            "No Java agent. Use a server configured for offline login.") | color(tui_tone_color(TuiTone::Muted)));
    }
    lines.push_back(group("3  Start, then join Minecraft"));
    lines.push_back(value("Direct Connection", listen, TuiTone::Accent));
    lines.push_back(value("Connection status", current.state == ProxyConnectionState::Listening ? "Listening" : running ? "Starting" : "Stopped"));
    lines.push_back(value("Minecraft session", running && session ? session->connection_label() : "No selected client session"));
    lines.push_back(setup_controls->Render());
    lines.push_back(text("F9 Logs: failures | F8 Status | README.md: launcher/socket details") | color(tui_tone_color(TuiTone::Muted)));
    return vbox(move(lines)) | yframe | flex;
}

string TuiConnection::settings_status() const {
    string status = "Not saved";
    if (saved_settings) {
        status = same_settings(settings, *saved_settings) ? "Saved" : "Unsaved changes";
    }
    if (checked_settings && same_settings(settings, *checked_settings)) {
        status += validation_error.empty() ? " | Valid" : " | Invalid";
    } else {
        status += " | Not checked";
    }
    return status;
}

Element TuiConnection::settings_view() {
    const bool checked = checked_settings && same_settings(settings, *checked_settings);
    auto status_tone = TuiTone::Muted;
    if (checked) {
        status_tone = validation_error.empty() ? TuiTone::Value : TuiTone::Error;
    }
    Elements lines{hbox({text(" Settings | ") | bold | color(tui_tone_color(TuiTone::Accent)),
        text(settings_status()) | color(tui_tone_color(status_tone))})};
    if (current.state != ProxyConnectionState::Stopped) {
        lines.push_back(text(applied_settings && same_settings(settings, *applied_settings)
                ? "Running with these settings" : "Running settings unchanged | Stop to apply edits") | color(tui_tone_color(TuiTone::Modified)));
    } else {
        lines.push_back(text("Stopped | Start uses these values") | color(tui_tone_color(TuiTone::Muted)));
    }
    if (checked_settings && same_settings(settings, *checked_settings) && !validation_error.empty()) {
        lines.push_back(paragraph(validation_error) | bold | color(tui_tone_color(TuiTone::Error)));
    }
    lines.push_back(group("Server connection"));
    lines.push_back(field("Server address", server_input));
    lines.push_back(field("Server port", server_port_input));
    lines.push_back(group("Minecraft connection"));
    lines.push_back(field("Local port", listen_port_input));
    lines.push_back(field("Mode", mode_input));
    lines.push_back(group("Capture"));
    lines.push_back(capture_input->Render() | color(tui_tone_color(settings.capture_enabled ? TuiTone::Value : TuiTone::Muted)));
    if (settings.capture_enabled) {
        lines.push_back(field("Output file (manual)", capture_path_input));
    }
    lines.push_back(advanced_input->Render() | color(tui_tone_color(advanced_input->Focused() ? TuiTone::Accent : TuiTone::Muted)));
    if (advanced) {
        lines.push_back(field("Listen address", listen_input));
        if (mode == AgentIntercept) {
            lines.push_back(field("Agent socket", agent_input));
        }
        if (settings.capture_enabled) {
            lines.push_back(field("Payload", payload_input));
            lines.push_back(field("Direction", direction_input));
            lines.push_back(field("Packet IDs", packets_input));
            lines.push_back(field("Maximum bytes", limit_input));
        }
    }
    if (!access.settings_path.empty()) {
        lines.push_back(paragraph("Save to: " + terminal_text(access.settings_path, MAXIMUM_INPUT_CHARACTERS)) | color(tui_tone_color(TuiTone::Muted)));
    }
    return vbox(move(lines)) | yframe | flex;
}

void TuiConnection::update_choices() {
    constexpr array<string_view, 3> mode_values{"agent-intercept", "relay", "offline-intercept"};
    constexpr array<string_view, 3> direction_values{"both", "c2s", "s2c"};
    settings.mode = mode_values[static_cast<size_t>(mode)];
    settings.capture_payload = "full";
    if (payload == MetadataOnly) {
        settings.capture_payload = "metadata";
    }
    settings.capture_direction = direction_values[static_cast<size_t>(direction)];
}

void TuiConnection::start() {
    if (current.state != ProxyConnectionState::Stopped || !validate_settings()) {
        configure();
        return;
    }
    const auto started = access.start(settings);
    notice_error = !started;
    open_when_ready = started.has_value();
    if (!started) {
        notice = started.error();
        configure();
        return;
    }
    applied_settings = settings;
    notice = "Starting...";
    refresh();
}

void TuiConnection::save() {
    if (!validate_settings()) {
        return;
    }
    const auto saved = access.save(settings);
    notice_error = !saved;
    if (!saved) {
        notice = saved.error();
        return;
    }
    saved_settings = settings;
    notice.clear();
}

bool TuiConnection::validate_settings() {
    if (!inputs_ready()) {
        return false;
    }
    update_choices();
    notice.clear();
    notice_error = false;
    if (access.validate) {
        const auto valid = access.validate(settings);
        checked_settings = settings;
        validation_error = valid ? "" : valid.error();
        if (!valid) {
            return false;
        }
    }
    return true;
}

void TuiConnection::refresh(std::optional<SessionSnapshot> selected_session, size_t active_connections) {
    session = move(selected_session);
    connections = active_connections;
    captures->refresh();
    if (page == Page::Capture && captures->closed()) {
        home();
    }
    update_choices();
    const auto snapshot = access.snapshot();
    if (snapshot.message != current.message && !snapshot.message.empty()) {
        notice = snapshot.message;
        if (snapshot.message == "Proxy listening. Connect Minecraft to " + snapshot.listen + '.') {
            notice.clear();
        }
        notice_error = snapshot.state == ProxyConnectionState::Stopped && snapshot.message != "Proxy stopped.";
    }
    current = snapshot;
    if (current.state == ProxyConnectionState::Stopped) {
        applied_settings.reset();
    }
    if (open_when_ready && workbench_available()) {
        page = Page::Workbench;
        open_when_ready = false;
    }
    if (page == Page::Workbench && !workbench_available()) {
        home();
    }
}

bool TuiConnection::workbench_available() const {
    return current.state == ProxyConnectionState::Listening;
}

bool TuiConnection::workspace_visible() const {
    return page == Page::Workbench && workbench_available();
}

void TuiConnection::select_page(Page destination) {
    if (destination == Page::Workbench && !workbench_available()) {
        return;
    }
    if (page == Page::Capture && destination != Page::Capture) {
        captures->cancel_loading();
    }
    page = destination;
    open_when_ready = false;
    if (page == Page::Settings) {
        server_input->TakeFocus();
    } else if (page == Page::Home || page == Page::Help) {
        home_button->TakeFocus();
    }
}

void TuiConnection::home() {
    select_page(Page::Home);
}

void TuiConnection::configure() {
    select_page(Page::Settings);
}

void TuiConnection::stop() {
    access.stop();
    home();
    notice = "Stopped. Configure the server or start again.";
    notice_error = false;
    refresh();
}

bool TuiConnection::key(unsigned char value) {
    if (value == '?' && (page == Page::Home || page == Page::Help)) {
        select_page(page == Page::Home ? Page::Help : Page::Home);
        return quit;
    }
    if (page == Page::Capture) {
        if (value == TERMINAL_KEY_QUIT) {
            captures->cancel_loading();
            quit = true;
        } else if (captures->key(value)) {
            home();
        }
        return quit;
    }
    if (value == TERMINAL_KEY_ESCAPE) {
        if (!root->OnEvent(Event::Escape)) {
            home();
        }
    } else if (value == TERMINAL_KEY_QUIT) {
        quit = true;
    } else if (value == '\r' || value == '\n') {
        root->OnEvent(Event::Return);
    } else if (value == '\t') {
        move_focus(false);
    } else if (value == TERMINAL_KEY_BACKSPACE || value == TERMINAL_KEY_DELETE) {
        root->OnEvent(Event::Backspace);
    } else if (value >= ' ' && value != 127) {
        root->OnEvent(Event::Character(static_cast<char>(value)));
    } else {
        root->OnEvent(Event::Special(string(1, static_cast<char>(value))));
    }
    return quit;
}

void TuiConnection::move_focus(bool reverse) {
    vector<Component> controls{home_button, navigation_settings_button};
    if (workbench_available()) {
        controls.push_back(workbench_button);
    }
    if (page == Page::Settings) {
        controls.insert(controls.end(), {server_input, server_port_input, listen_port_input, mode_input, capture_input});
        if (settings.capture_enabled) {
            controls.push_back(capture_path_input);
        }
        controls.push_back(advanced_input);
        if (advanced) {
            controls.push_back(listen_input);
            if (mode == AgentIntercept) {
                controls.push_back(agent_input);
            }
            if (settings.capture_enabled) {
                controls.insert(controls.end(), {payload_input, direction_input, packets_input, limit_input});
            }
        }
        if (access.validate) {
            controls.push_back(validate_button);
        }
        controls.push_back(save_button);
        if (current.state == ProxyConnectionState::Stopped) {
            controls.push_back(apply_button);
        }
        controls.push_back(back_button);
    } else if (page == Page::Help) {
        controls.push_back(setup_buttons[0]);
        if (current.state == ProxyConnectionState::Stopped && !settings.server_address.empty()) {
            controls.push_back(setup_buttons[1]);
        }
        if (workbench_available()) {
            controls.push_back(setup_buttons[2]);
        }
        controls.push_back(setup_buttons[3]);
    } else if (page == Page::Home) {
        if (current.state == ProxyConnectionState::Stopped) {
            if (!settings.server_address.empty()) {
                controls.push_back(start_button);
            }
        } else {
            controls.push_back(stop_button);
        }
        if (workbench_available()) {
            controls.push_back(home_workbench_button);
        }
        controls.insert(controls.end(), {settings_button, capture_button, help_button, quit_button});
    }
    size_t index = 0;
    for (size_t candidate = 0; candidate < controls.size(); ++candidate) {
        if (controls[candidate]->Focused()) {
            index = candidate;
            break;
        }
    }
    if (reverse) {
        index = (index + controls.size() - 1) % controls.size();
    } else {
        index = (index + 1) % controls.size();
    }
    root->OnEvent(Event::Escape);
    controls[index]->TakeFocus();
}

void TuiConnection::paste(unsigned char value) {
    if (page == Page::Capture) {
        captures->paste(value);
        return;
    }
    for (const auto& component : inputs) {
        if (component->Focused()) {
            component->OnEvent(Event::Character(static_cast<char>(value)));
            return;
        }
    }
}

bool TuiConnection::quit_requested() const {
    return quit;
}

void TuiConnection::mouse_event(string_view sequence) {
    auto mouse = decode_terminal_mouse(sequence, mouse_columns, mouse_rows);
    if (!mouse) {
        return;
    }
    root->OnEvent(Event::Mouse(sequence, *mouse));
}

void TuiConnection::escape(string_view sequence) {
    if (page == Page::Capture) {
        captures->escape(sequence);
    } else if (sequence == "\x1b[Z") {
        move_focus(true);
    } else if (sequence.starts_with("\x1b[<") && (sequence.ends_with('M') || sequence.ends_with('m'))) {
        mouse_event(sequence);
    } else {
        root->OnEvent(Event::Special(sequence));
    }
}

string TuiConnection::render_navigation(size_t columns) {
    mouse_columns = 0;
    mouse_rows = 0;
    if (columns == 0) {
        return {};
    }
    columns = std::min(columns, MAXIMUM_TERMINAL_COLUMNS);
    mouse_columns = columns;
    mouse_rows = NAVIGATION_ROWS;
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(NAVIGATION_ROWS)));
    Render(screen, navigation_view());
    return screen.ToString();
}

string TuiConnection::render(size_t columns, size_t rows) {
    update_choices();
    if (page == Page::Capture) {
        return captures->render(columns + 1, rows);
    }
    mouse_columns = 0;
    mouse_rows = 0;
    if (columns < MINIMUM_CONNECTION_COLUMNS - 1 || rows < MINIMUM_CONNECTION_ROWS) {
        return "Resize to at least 60 columns x 18 rows. Ctrl+D quits.";
    }
    columns = std::min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = std::min(rows, MAXIMUM_TERMINAL_ROWS);
    mouse_columns = columns;
    mouse_rows = rows;
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());
    return screen.ToString();
}

}
