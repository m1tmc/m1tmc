#include "ui/TuiConnection.hpp"
#include "ui/TuiModel.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <utility>

namespace m1tmc {

using ftxui::Button;
using ftxui::ButtonOption;
using ftxui::CatchEvent;
using ftxui::Checkbox;
using ftxui::Color;
using ftxui::Component;
using ftxui::Container::Horizontal;
using ftxui::Container::Vertical;
using ftxui::Dimension::Fixed;
using ftxui::Dropdown;
using ftxui::Element;
using ftxui::Elements;
using ftxui::EntryState;
using ftxui::Event;
using ftxui::Input;
using ftxui::InputOption;
using ftxui::Maybe;
using ftxui::Mouse;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::bold;
using ftxui::borderRounded;
using ftxui::color;
using ftxui::dim;
using ftxui::flex;
using ftxui::filler;
using ftxui::hbox;
using ftxui::inverted;
using ftxui::paragraph;
using ftxui::separator;
using ftxui::size;
using ftxui::text;
using ftxui::vbox;
using ftxui::yframe;
using std::array;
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
constexpr int MOUSE_BUTTON_MASK = 0x03;
constexpr int MOUSE_SHIFT_FLAG = 0x04;
constexpr int MOUSE_META_FLAG = 0x08;
constexpr int MOUSE_CONTROL_FLAG = 0x10;
constexpr int MOUSE_MOTION_FLAG = 0x20;
constexpr int MOUSE_WHEEL_FLAG = 0x40;
constexpr int MOUSE_WHEEL_DIRECTION_FLAG = 0x01;
const auto ACCENT = Color::CyanLight;

Element field(string label, const Component& component) {
    auto name = text(move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | dim;
    return hbox({name, component->Render() | flex});
}

Element value(string label, string contents) {
    auto name = text(move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | dim;
    auto contents_view = paragraph(terminal_text(contents, MAXIMUM_INPUT_CHARACTERS)) | flex;
    return hbox({name, contents_view});
}

Element button_label(const EntryState& state, bool selected = false) {
    auto label = text(" " + state.label + " ");
    if (state.focused) {
        return label | bold | inverted;
    }
    if (selected) {
        return label | bold | color(ACCENT);
    }
    return label;
}

ButtonOption button_style() {
    ButtonOption style;
    style.transform = [](const EntryState& state) {
        return button_label(state);
    };
    return style;
}

string mode_label(string_view mode) {
    if (mode == "relay") {
        return "Relay";
    }
    if (mode == "offline-intercept") {
        return "Offline intercept";
    }
    return "Agent intercept";
}

}

TuiConnection::TuiConnection(ProxyConnectionAccess access) : access(move(access)), settings(this->access.settings), notice(this->access.message) {
    notice_error = !notice.empty();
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

Component TuiConnection::input(string& contents, string placeholder) {
    auto style = InputOption::Default();
    style.multiline = false;
    auto component = Input(&contents, move(placeholder), style);
    component = CatchEvent(component, [&contents](Event event) {
        return event.is_character() && contents.size() + event.character().size() > MAXIMUM_INPUT_CHARACTERS;
    });
    inputs.push_back(component);
    return component;
}

Component TuiConnection::navigation_button(string label, Page destination) {
    auto style = button_style();
    style.transform = [this, destination](const EntryState& state) {
        return button_label(state, page == destination);
    };
    return Button(move(label), [this, destination] {
        select_page(destination);
    }, style);
}

void TuiConnection::build_navigation() {
    home_button = navigation_button("Home", Page::Home);
    navigation_settings_button = navigation_button("Settings", Page::Settings);
    workbench_button = navigation_button("Workbench", Page::Workbench);
    auto disabled_workbench = Renderer([] {
        return text(" Workbench ") | dim;
    });
    auto enabled_workbench = Maybe(workbench_button, [this] {
        return workbench_available();
    });
    auto unavailable_workbench = Maybe(disabled_workbench, [this] {
        return !workbench_available();
    });
    navigation = Horizontal({home_button, navigation_settings_button, enabled_workbench, unavailable_workbench});
}

void TuiConnection::build_home() {
    start_button = Button("Start proxy", [this] { start(); }, button_style());
    stop_button = Button("Stop proxy", [this] { stop(); }, button_style());
    settings_button = Button("Configure", [this] { configure(); }, button_style());
    quit_button = Button("Quit", [this] { quit = true; }, button_style());
    auto start_control = Maybe(start_button, [this] {
        return current.state == ProxyConnectionState::Stopped;
    });
    auto stop_control = Maybe(stop_button, [this] {
        return current.state != ProxyConnectionState::Stopped;
    });
    home_controls = Horizontal({start_control, stop_control, settings_button, quit_button});
}

void TuiConnection::build_settings() {
    server_input = input(settings.server_address, "Minecraft server address");
    server_port_input = input(settings.server_port, "Server port");
    listen_input = input(settings.listen_address, "Local IP address");
    listen_port_input = input(settings.listen_port, "Local port");
    agent_input = input(settings.agent_socket, "Java agent socket path");
    capture_path_input = input(settings.capture_path, "New .jsonl file path");
    packets_input = input(settings.capture_packets, "all or comma-separated packet IDs");
    limit_input = input(settings.capture_maximum_bytes, "Maximum bytes; 0 is unlimited");
    mode_input = Dropdown(&modes, &mode);
    payload_input = Dropdown(&payloads, &payload);
    direction_input = Dropdown(&directions, &direction);
    capture_input = Checkbox("Record Play packets to a file", &settings.capture_enabled);
    advanced_input = Checkbox("Show advanced settings", &advanced);
    save_button = Button("Save settings", [this] { save(); }, button_style());
    back_button = Button("Home", [this] { home(); }, button_style());

    auto capture_fields = Vertical({capture_path_input, payload_input, direction_input});
    auto agent_field = Maybe(agent_input, [this] {
        return mode == AgentIntercept;
    });
    auto packet_field = Maybe(packets_input, &settings.capture_enabled);
    auto limit_field = Maybe(limit_input, &settings.capture_enabled);
    auto advanced_fields = Vertical({listen_input, agent_field, packet_field, limit_field});
    auto buttons = Horizontal({save_button, back_button});
    settings_controls = Vertical({server_input, server_port_input, listen_port_input, mode_input, capture_input,
        Maybe(capture_fields, &settings.capture_enabled), advanced_input, Maybe(advanced_fields, &advanced), buttons});
}

void TuiConnection::build_components() {
    build_navigation();
    build_home();
    build_settings();
    auto home_page = Maybe(home_controls, [this] {
        return page == Page::Home;
    });
    auto settings_page = Maybe(settings_controls, [this] {
        return page == Page::Settings;
    });
    auto controls = Vertical({navigation, home_page, settings_page});
    root = Renderer(controls, [this] {
        return screen_view();
    });
}

Element TuiConnection::navigation_view() {
    string state = "STOPPED";
    if (current.state == ProxyConnectionState::Starting) {
        state = "STARTING";
    } else if (current.state == ProxyConnectionState::Listening) {
        state = "LISTENING";
    }
    auto brand = text(" m1tmc ") | bold | color(ACCENT);
    auto status = text(state + " ") | color(ACCENT);
    auto bar = hbox({brand, navigation->Render(), filler(), status});
    return vbox({bar, separator()});
}

Element TuiConnection::screen_view() {
    Element body;
    if (page == Page::Settings) {
        body = settings_view();
    } else {
        body = home_view();
    }
    string message = notice;
    if (message.empty() && !workbench_available()) {
        message = "Start the proxy to inspect live sessions in Workbench.";
    }
    auto message_color = Color(Color::Default);
    if (notice_error) {
        message_color = Color::RedLight;
    }
    auto message_view = paragraph(terminal_text(message, MAXIMUM_INPUT_CHARACTERS)) | color(message_color);
    auto shortcuts = paragraph(" F10 Home  F11 Settings  F12 Stop | Tab focus  Enter select  Esc back") | dim;
    return vbox({navigation_view(), body | borderRounded | flex, separator(), message_view, shortcuts});
}

Element TuiConnection::home_view() {
    string active_mode = settings.mode;
    string agent_socket = settings.agent_socket;
    string capture = "Off";
    if (settings.capture_enabled) {
        capture = settings.capture_path;
    }
    if (!current.mode.empty()) {
        active_mode = current.mode;
        agent_socket = current.agent_socket;
        capture = current.capture;
    }
    string server = "Not configured";
    if (!settings.server_address.empty()) {
        server = settings.server_address + ':' + settings.server_port;
    }
    if (!current.server.empty()) {
        server = current.server;
    }
    string listen = settings.listen_address + ':' + settings.listen_port;
    if (!current.listen.empty()) {
        listen = current.listen;
    }

    Elements lines;
    lines.push_back(text(" Home") | bold | color(ACCENT));
    lines.push_back(separator());
    lines.push_back(value("Server", server));
    lines.push_back(value("Local proxy", listen));
    lines.push_back(value("Mode", mode_label(active_mode)));
    lines.push_back(value("Capture", capture));
    lines.push_back(separator());
    if (active_mode == "agent-intercept") {
        lines.push_back(paragraph("Agent intercept reads encrypted online sessions using the Java agent. The agent and proxy must use the same socket path."));
        if (agent_socket.empty()) {
            agent_socket = "Set a path under Advanced settings";
        }
        lines.push_back(value("Agent socket", agent_socket));
    } else if (active_mode == "relay") {
        lines.push_back(paragraph("Relay forwards traffic unchanged. Encrypted Play traffic remains opaque."));
    } else {
        lines.push_back(paragraph("Offline intercept is for servers that do not require online authentication."));
    }
    if (workbench_available()) {
        lines.push_back(paragraph("Connect Minecraft to " + current.listen + ". Select Workbench to inspect the available sessions."));
    }
    lines.push_back(filler());
    lines.push_back(home_controls->Render());
    return vbox(move(lines)) | yframe | flex;
}

Element TuiConnection::settings_view() {
    Elements lines;
    lines.push_back(text(" Settings") | bold | color(ACCENT));
    lines.push_back(separator());
    lines.push_back(field("Server address", server_input));
    lines.push_back(field("Server port", server_port_input));
    lines.push_back(field("Listen port", listen_port_input));
    lines.push_back(field("Mode", mode_input));
    lines.push_back(separator());
    lines.push_back(capture_input->Render());
    if (settings.capture_enabled) {
        lines.push_back(field("Capture file", capture_path_input));
        lines.push_back(field("Payload", payload_input));
        lines.push_back(field("Direction", direction_input));
    }
    lines.push_back(separator());
    lines.push_back(advanced_input->Render());
    if (advanced) {
        lines.push_back(field("Listen address", listen_input));
        if (mode == AgentIntercept) {
            lines.push_back(field("Agent socket", agent_input));
        }
        if (settings.capture_enabled) {
            lines.push_back(field("Packet IDs", packets_input));
            lines.push_back(field("Maximum bytes", limit_input));
        }
    }
    lines.push_back(separator());
    lines.push_back(hbox({save_button->Render(), text("  "), back_button->Render()}));
    lines.push_back(paragraph("Saved settings: " + terminal_text(access.settings_path, MAXIMUM_INPUT_CHARACTERS)) | dim);
    if (current.state != ProxyConnectionState::Stopped) {
        lines.push_back(paragraph("Stop the proxy before applying connection changes. Save keeps them for the next start.") | dim);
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
    update_choices();
    const auto started = access.start(settings);
    notice_error = !started;
    open_when_ready = started.has_value();
    if (!started) {
        notice = started.error();
        configure();
        return;
    }
    notice = "Starting proxy...";
}

void TuiConnection::save() {
    update_choices();
    const auto saved = access.save(settings);
    notice_error = !saved;
    if (!saved) {
        notice = saved.error();
        return;
    }
    notice = "Settings saved. Start applies them to the next proxy session.";
}

void TuiConnection::refresh() {
    update_choices();
    const auto snapshot = access.snapshot();
    if (snapshot.message != current.message && !snapshot.message.empty()) {
        notice = snapshot.message;
        notice_error = snapshot.state == ProxyConnectionState::Stopped;
    }
    current = snapshot;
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
    page = destination;
    open_when_ready = false;
    if (page == Page::Settings) {
        server_input->TakeFocus();
    } else if (page == Page::Home) {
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
    notice = "Proxy stopped. Configure it or start again.";
    notice_error = false;
    refresh();
}

bool TuiConnection::key(unsigned char value) {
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
    } else if (value >= ' ' && value < 127) {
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
            controls.insert(controls.end(), {capture_path_input, payload_input, direction_input});
        }
        controls.push_back(advanced_input);
        if (advanced) {
            controls.push_back(listen_input);
            if (mode == AgentIntercept) {
                controls.push_back(agent_input);
            }
            if (settings.capture_enabled) {
                controls.insert(controls.end(), {packets_input, limit_input});
            }
        }
        controls.insert(controls.end(), {save_button, back_button});
    } else if (page == Page::Home) {
        if (current.state == ProxyConnectionState::Stopped) {
            controls.push_back(start_button);
        } else {
            controls.push_back(stop_button);
        }
        controls.insert(controls.end(), {settings_button, quit_button});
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
    if (value < ' ' || value >= 127) {
        return;
    }
    for (const auto& component : inputs) {
        if (component->Focused()) {
            component->OnEvent(Event::Character(static_cast<char>(value)));
            return;
        }
    }
}

void TuiConnection::mouse_event(string_view sequence) {
    array<int, 3> values{};
    auto remaining = sequence.substr(3, sequence.size() - 4);
    for (size_t index = 0; index < values.size(); ++index) {
        const auto separator = remaining.find(';');
        const bool more_values_expected = index + 1 < values.size();
        if (more_values_expected && separator == string_view::npos) {
            return;
        }
        if (!more_values_expected && separator != string_view::npos) {
            return;
        }
        const auto token = remaining.substr(0, separator);
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), values[index]);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size()) {
            return;
        }
        if (more_values_expected) {
            remaining.remove_prefix(separator + 1);
        } else {
            remaining = {};
        }
    }
    const int flags = values[0];
    const int column = values[1];
    const int row = values[2];
    if (flags < 0 || column <= 0 || row <= 0) {
        return;
    }
    Mouse mouse;
    mouse.button = static_cast<Mouse::Button>(flags & MOUSE_BUTTON_MASK);
    if (flags & MOUSE_WHEEL_FLAG) {
        mouse.button = Mouse::WheelUp;
        if (flags & MOUSE_WHEEL_DIRECTION_FLAG) {
            mouse.button = Mouse::WheelDown;
        }
    }
    mouse.motion = Mouse::Pressed;
    if (flags & MOUSE_MOTION_FLAG) {
        mouse.motion = Mouse::Moved;
    } else if (sequence.ends_with('m')) {
        mouse.motion = Mouse::Released;
    }
    mouse.shift = flags & MOUSE_SHIFT_FLAG;
    mouse.meta = flags & MOUSE_META_FLAG;
    mouse.control = flags & MOUSE_CONTROL_FLAG;
    mouse.x = column - 1;
    mouse.y = row - 1;
    root->OnEvent(Event::Mouse(sequence, mouse));
}

void TuiConnection::escape(string_view sequence) {
    if (sequence == "\x1b[Z") {
        move_focus(true);
    } else if (sequence.starts_with("\x1b[<") && (sequence.ends_with('M') || sequence.ends_with('m'))) {
        mouse_event(sequence);
    } else {
        root->OnEvent(Event::Special(sequence));
    }
}

string TuiConnection::render_navigation(size_t columns) {
    if (columns == 0) {
        return {};
    }
    columns = std::min(columns, MAXIMUM_TERMINAL_COLUMNS);
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(NAVIGATION_ROWS)));
    Render(screen, navigation_view());
    return screen.ToString();
}

string TuiConnection::render(size_t columns, size_t rows) {
    if (columns < MINIMUM_CONNECTION_COLUMNS - 1 || rows < MINIMUM_CONNECTION_ROWS) {
        return "Resize to at least 60 columns x 18 rows. Ctrl+D quits.";
    }
    columns = std::min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = std::min(rows, MAXIMUM_TERMINAL_ROWS);
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());
    return screen.ToString();
}

}
