// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiConnection.hpp"

#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/components/TuiLayout.hpp"
#include "platform/Files.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <charconv>
#include <cstdint>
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
    return Renderer([label = move(label)] { return text("[" + label + "]") | color(tui_tone_color(TuiTone::Muted)) | dim; });
}

bool active_settings_match(const ProxySettings& left, const ProxySettings& right) {
    if (left.server_address != right.server_address || left.server_port != right.server_port || left.listen_address != right.listen_address ||
        left.listen_port != right.listen_port || left.mode != right.mode || left.play_log != right.play_log || left.capture_enabled != right.capture_enabled) {
        return false;
    }
    if (left.mode == "agent-intercept" && left.agent_socket != right.agent_socket) {
        return false;
    }
    return !left.capture_enabled || (left.capture_path == right.capture_path && left.capture_payload == right.capture_payload &&
        left.capture_direction == right.capture_direction && left.capture_packets == right.capture_packets && left.capture_maximum_bytes == right.capture_maximum_bytes);
}

string capture_limit_label(string_view input) {
    std::uint64_t bytes = 0;
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), bytes);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size()) {
        return {};
    }
    if (bytes == 0) {
        return "Unlimited";
    }
    constexpr array<std::pair<std::uint64_t, string_view>, 3> units{{{1073741824, "GiB"}, {1048576, "MiB"}, {1024, "KiB"}}};
    for (const auto& [scale, unit] : units) {
        if (bytes >= scale) {
            string label = std::to_string(bytes / scale) + " " + string(unit);
            if (bytes % scale != 0) {
                const auto remainder = bytes % scale;
                label += " + " + std::to_string(remainder) + (remainder == 1 ? " byte" : " bytes");
            }
            return label;
        }
    }
    return std::to_string(bytes) + " bytes";
}

string pane_percent(std::optional<size_t> percent) {
    return percent ? std::to_string(*percent) : "auto";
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

TuiConnection::TuiConnection(ProxyConnectionAccess access, TuiPreferencesAccess preferences_access)
    : access(move(access)), settings(this->access.settings), initial_settings(settings), preferences_access(move(preferences_access)), notice(this->access.message) {
    captures = std::make_unique<TuiCaptureFiles>(CaptureInspectionOptions{}, true);
    notice_error = !notice.empty();
    if (this->access.settings_saved) {
        saved_settings = settings;
        checked_settings = settings;
    }
    for (const auto& view : TUI_PANE_VIEWS) {
        if (view.supports_panes) {
            pane_views.push_back(view);
            pane_labels.emplace_back(view.label);
        }
    }
    load_choices();
    load_preferences();
    build_components();
    refresh();
}

TuiConnection::~TuiConnection() = default;

Component TuiConnection::input(string& contents, string placeholder, SettingsCategory category) {
    auto style = InputOption::Default();
    style.multiline = false;
    auto component = Input(&contents, move(placeholder), style);
    auto state = make_shared<TuiTextInput>();
    input_states.push_back(state);
    auto control = CatchEvent(component, [this, &contents, component, state](Event event) { return input_event(component, contents, *state, event); });
    inputs.push_back(control);
    input_categories.push_back(category);
    return control;
}

bool TuiConnection::input_event(const Component& component, string& contents, TuiTextInput& state, Event event) {
    if (event.is_character() || event == Event::Backspace || event == Event::Delete) {
        settings_edited();
    }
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

bool TuiConnection::inputs_ready(bool appearance) {
    for (size_t index = 0; index < input_states.size(); ++index) {
        const bool appearance_input = input_categories[index] == Appearance;
        if (appearance_input != appearance) {
            continue;
        }
        if (!input_states[index]->ready()) {
            notice = input_states[index]->error();
            notice_error = true;
            configure();
            category = input_categories[index];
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
    home_button = navigation_button("F10 Home", Page::Home);
    navigation_settings_button = navigation_button("F11 Settings", Page::Settings);
    workbench_button = navigation_button("Workbench", Page::Workbench);
    auto disabled_workbench = Renderer([] { return text(" Workbench ") | dim; });
    auto enabled_workbench = Maybe(workbench_button, [this] { return workbench_available(); });
    auto unavailable_workbench = Maybe(disabled_workbench, [this] { return !workbench_available(); });
    auto stop_style = tui_button_style();
    stop_style.transform = [](const EntryState& state) { return tui_button_label(state, true, true); };
    navigation_stop_button = Button("F12 Stop", [this] { stop(); }, stop_style);
    auto stop_control = Maybe(navigation_stop_button, [this] { return page != Page::Home && current.state != ProxyConnectionState::Stopped; });
    navigation = Horizontal({home_button, navigation_settings_button, enabled_workbench, unavailable_workbench, stop_control});
}

void TuiConnection::build_home() {
    auto action_style = tui_button_style();
    action_style.transform = [](const EntryState& state) { return tui_button_label(state, true); };
    start_button = Button("Start", [this] { start(); }, action_style);
    auto stop_style = tui_button_style();
    stop_style.transform = [](const EntryState& state) { return tui_button_label(state, true, true); };
    stop_button = Button("F12 Stop", [this] { stop(); }, stop_style);
    settings_button = Button("Configure", [this] { configure(); }, tui_button_style());
    help_button = Button("? Setup help", [this] { select_page(Page::Help); }, tui_button_style());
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
    auto disabled_start = Maybe(unavailable("Start disabled"), [this, can_start] { return current.state == ProxyConnectionState::Stopped && !can_start(); });
    auto workbench = Maybe(home_workbench_button, [this] { return workbench_available(); });
    auto disabled_workbench = Maybe(unavailable("Open Workbench"), [this] { return !workbench_available(); });
    auto primary = Horizontal({start_control, disabled_start, stop_control, workbench, disabled_workbench, settings_button});
    auto primary_view = Renderer(primary, [this, can_start, disabled_start, disabled_workbench] {
        vector<Component> buttons;
        vector<string> labels;
        if (current.state == ProxyConnectionState::Stopped) {
            buttons.push_back(can_start() ? start_button : disabled_start);
            labels.push_back(can_start() ? "Start" : "Start disabled");
        } else {
            buttons.push_back(stop_button);
            labels.push_back("F12 Stop");
        }
        buttons.push_back(workbench_available() ? home_workbench_button : disabled_workbench);
        labels.push_back("Open Workbench");
        buttons.push_back(settings_button);
        labels.push_back("Configure");
        return tui_button_rows(buttons, labels, mouse_columns);
    });
    auto secondary = Horizontal({capture_button, help_button, quit_button});
    auto secondary_view = Renderer(secondary, [this] {
        return tui_button_rows({capture_button, help_button, quit_button}, {"Open capture", "? Setup help", "Quit"}, mouse_columns);
    });
    home_controls = Renderer(Vertical({primary_view, secondary_view}), [this, primary_view, secondary_view] {
        if (mouse_columns >= 100) {
            return hbox({primary_view->Render(), text("    "), secondary_view->Render()});
        }
        return vbox({primary_view->Render(), secondary_view->Render()});
    });
}

void TuiConnection::build_settings() {
    server_input = input(settings.server_address, "mc.example.net (no port)");
    server_port_input = input(settings.server_port, "Server port");
    listen_input = input(settings.listen_address, "Local IP address");
    listen_port_input = input(settings.listen_port, "Local port");
    agent_input = input(settings.agent_socket, "Java agent socket path");
    capture_path_input = input(settings.capture_path, "New .jsonl file path", Capture);
    packets_input = input(settings.capture_packets, "all or comma-separated packet IDs", Capture);
    limit_input = input(settings.capture_maximum_bytes, "Maximum bytes; 0 is unlimited", Capture);
    width_input = input(pane_width, "auto", Appearance);
    height_input = input(pane_height, "auto", Appearance);
    auto choice_style = MenuOption::Vertical();
    choice_style.entries_option.transform = [](const EntryState& state) {
        auto label = text(string(state.active ? "(*) " : "( ) ") + state.label) |
            color(tui_tone_color(state.active ? TuiTone::Value : TuiTone::Muted));
        if (state.focused) {
            label = label | bold | underlined | color(tui_tone_color(TuiTone::Accent));
        }
        return label;
    };
    choice_style.on_change = [this] { settings_edited(); };
    mode_input = Menu(&modes, &mode, choice_style);
    payload_input = Menu(&payloads, &payload, choice_style);
    direction_input = Menu(&directions, &direction, choice_style);
    log_input = Menu(&log_modes, &log_mode, choice_style);
    auto capture_style = ftxui::CheckboxOption::Simple();
    capture_style.on_change = [this] {
        capture_input->TakeFocus();
        settings_edited();
    };
    capture_input = Checkbox("Record Play packets", &settings.capture_enabled, capture_style);
    auto color_style = ftxui::CheckboxOption::Simple();
    color_style.on_change = [this] {
        colors_input->TakeFocus();
        settings_edited();
    };
    colors_input = Checkbox("Packet-family colors", &preferences.packet_colors, color_style);
    auto pane_style = MenuOption::Vertical();
    pane_style.entries_option.transform = [](const EntryState& state) { return tui_button_label(state, state.active); };
    pane_style.on_change = [this] {
        if (!store_pane()) {
            pane_index = editing_pane;
            pane_open = false;
            return;
        }
        load_pane();
    };
    pane_style.on_enter = [this] {
        pane_open = false;
        pane_selector->TakeFocus();
    };
    auto pane_menu = Menu(&pane_labels, &pane_index, pane_style);
    pane_list = CatchEvent(pane_menu, [this, pane_menu](Event event) {
        if (event.is_mouse() && event.mouse().button == Mouse::Left && event.mouse().motion == Mouse::Pressed &&
            pane_list_area.Contain(event.mouse().x, event.mouse().y)) {
            pane_menu->OnEvent(event);
            if (pane_open) {
                pane_open = false;
                pane_selector->TakeFocus();
            }
            return true;
        }
        return false;
    });
    pane_selector = Button(&pane_title, [this] {
        pane_open = !pane_open;
        if (pane_open) {
            pane_list->TakeFocus();
        }
    }, tui_button_style());
    auto pane_controls = Vertical({pane_selector, Maybe(pane_list, &pane_open)});
    auto pane_view = Renderer(pane_controls, [this] {
        if (pane_open) {
            return vbox({pane_selector->Render(), pane_list->Render() | yframe | size(ftxui::HEIGHT, ftxui::LESS_THAN, 6) | ftxui::reflect(pane_list_area)});
        }
        return pane_selector->Render();
    });
    pane_input = CatchEvent(pane_view, [this](Event event) {
        if (pane_open && event == Event::Escape) {
            pane_open = false;
            pane_selector->TakeFocus();
            return true;
        }
        return false;
    });
    auto category_style = MenuOption::Horizontal();
    category_style.entries_option.transform = [this](const EntryState& state) {
        auto label = state;
        if (category_pending(state.index)) {
            label.label += "*";
        }
        return tui_button_label(label, state.active);
    };
    category_style.on_change = [this] {
        pane_open = false;
        settings_scroll.reset();
        notice.clear();
        notice_error = false;
    };
    category_menu = Menu(&categories, &category, category_style);
    validate_button = Button("Check", [this] { validate_settings(); }, tui_button_style());
    save_button = Button("Save settings", [this] { save(); }, tui_button_style());
    discard_button = Button("Discard", [this] { discard_settings(); }, tui_button_style());
    reset_button = Button("Defaults", [this] { reset_category(); }, tui_button_style());
    auto check = Maybe(validate_button, [this] { return category != Appearance && static_cast<bool>(access.validate); });
    auto discard = Maybe(discard_button, [this] { return can_discard(); });
    auto disabled_discard = Maybe(unavailable("Discard"), [this] { return !can_discard(); });
    auto action_controls = Horizontal({save_button, discard, disabled_discard, reset_button, check});
    settings_actions = Renderer(action_controls, [this, disabled_discard] {
        vector<Component> buttons{save_button, can_discard() ? discard_button : disabled_discard, reset_button};
        vector<string> labels{"Save settings", "Discard", "Defaults"};
        if (category != Appearance && access.validate) {
            buttons.push_back(validate_button);
            labels.push_back("Check");
        }
        return tui_button_rows(buttons, labels, mouse_columns);
    });
    auto connection_fields = Vertical({server_input, server_port_input, listen_port_input, listen_input, mode_input,
        Maybe(agent_input, [this] { return mode == AgentIntercept; })});
    auto capture_fields = Vertical({capture_input, Maybe(Vertical({capture_path_input, payload_input, direction_input, packets_input, limit_input}),
        &settings.capture_enabled)});
    auto appearance_fields = Vertical({colors_input, pane_input, width_input, height_input});
    settings_controls = Vertical({category_menu, Maybe(connection_fields, [this] { return category == Connection; }),
        Maybe(capture_fields, [this] { return category == Capture; }),
        Maybe(appearance_fields, [this] { return category == Appearance && static_cast<bool>(preferences_access.save); }),
        Maybe(log_input, [this] { return category == Logging; }), settings_actions});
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
    if (mouse_columns < 110) {
        return tui_shell(vbox({hbox({brand, navigation->Render(), filler()}), status}));
    }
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
        contents.push_back(paragraph(category == Appearance ? "Save / Discard: Appearance only | Defaults: all appearance" :
            "Save / Discard: Connection, Capture, Logging | Defaults: current category") | color(tui_tone_color(TuiTone::Muted)));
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
    auto shortcuts = text(page == Page::Home || page == Page::Help
            ? " Tab/Shift+Tab focus | Enter select"
            : " Tab/Shift+Tab focus | Arrows choose | Enter/Space select | Esc Home") | color(tui_tone_color(TuiTone::Muted));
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
            listener = "LISTENING | " + std::to_string(connections) + (connections == 1 ? " client connected" : " clients connected");
        }
    }
    Elements connection_lines{group("Connection"), value("Minecraft server", server, TuiTone::Field),
        value("Join from Minecraft", listen, TuiTone::Accent), value("Mode", mode_label(active_mode), TuiTone::Type)};
    Elements lines{group("Session"), value("Listener", listener, listener_tone)};
    if (running && connections > 1) {
        lines.push_back(value("Active connections", std::to_string(connections) + " | Tab selects in Workbench", TuiTone::Value));
    }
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
        configuration += active_settings_match(settings, *applied_settings) ? " | Active" : " | Restart required";
    }
    if (!running && (!saved_settings || settings != *saved_settings)) {
        configuration += " | Start uses edits";
    }
    connection_lines.push_back(value("Settings", configuration, TuiTone::Muted));
    Element overview;
    if (mouse_columns >= 110) {
        const auto left_columns = static_cast<int>((mouse_columns - 3) / 2);
        overview = hbox({vbox(move(connection_lines)) | size(ftxui::WIDTH, ftxui::EQUAL, left_columns), text("   "), vbox(move(lines)) | flex});
    } else {
        connection_lines.push_back(text(""));
        connection_lines.insert(connection_lines.end(), lines.begin(), lines.end());
        overview = vbox(move(connection_lines));
    }
    return vbox({text(" Home | Minecraft protocol workbench") | bold | color(tui_tone_color(TuiTone::Accent)),
        separator() | dim, text(""), overview, text(""), home_controls->Render(), filler()}) | yframe | flex;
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
            lines.push_back(text("Set Agent socket in Settings > Connection.") | color(tui_tone_color(TuiTone::Error)));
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
        status = settings == *saved_settings ? "Saved" : "Unsaved changes";
    }
    if (checked_settings && settings == *checked_settings) {
        status += validation_error.empty() ? " | Valid inputs" : " | Invalid inputs";
    } else {
        status += " | Not checked";
    }
    return status;
}

Element TuiConnection::settings_view() {
    const bool appearance = category == Appearance;
    const bool checked = checked_settings && settings == *checked_settings;
    const bool pending = appearance ? preferences_edited() : !saved_settings || settings != *saved_settings;
    const auto status_tone = checked && !appearance ? (validation_error.empty() ? TuiTone::Value : TuiTone::Error)
                                                  : pending ? TuiTone::Modified : TuiTone::Muted;
    Elements heading{hbox({text(appearance ? " Settings | Appearance: " : " Settings | Startup: ") | bold | color(tui_tone_color(TuiTone::Accent)),
        text(appearance ? preferences_status() : settings_status()) | color(tui_tone_color(status_tone))}), category_menu->Render()};
    Elements lines{text("")};
    if (appearance) {
        lines.push_back(paragraph("Save applies appearance now and on future launches.") | color(tui_tone_color(TuiTone::Muted)));
        if (!preferences_access.save) {
            lines.push_back(paragraph("Workbench preferences are unavailable in this view.") | color(tui_tone_color(TuiTone::Error)));
        } else {
            lines.push_back(text(""));
            lines.push_back(group("Colors"));
            lines.push_back(colors_input->Render());
            const char* no_color = std::getenv("NO_COLOR");
            if (no_color && *no_color) {
                lines.push_back(text("NO_COLOR currently overrides packet colors.") | color(tui_tone_color(TuiTone::Modified)));
            }
            lines.push_back(text(""));
            lines.push_back(group("Pane proportions"));
            lines.push_back(hbox({text("Workspace") | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | color(tui_tone_color(TuiTone::Muted)),
                pane_input->Render() | size(ftxui::WIDTH, ftxui::LESS_THAN, 29)}));
            lines.push_back(field("Left pane width %", width_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 8));
            lines.push_back(field("Top pane height %", height_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 8));
            lines.push_back(paragraph("10-90%, or auto. Width for side-by-side panes; height for stacked panes.") | color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(paragraph("Dragging a Workbench divider saves its proportions immediately.") | color(tui_tone_color(TuiTone::Muted)));
            if (!preferences_error.empty()) {
                lines.push_back(paragraph(preferences_error) | color(tui_tone_color(TuiTone::Error)));
            }
        }
    } else {
        if (current.state != ProxyConnectionState::Stopped) {
            lines.push_back(paragraph(applied_settings && active_settings_match(settings, *applied_settings) ? "Running with these settings" :
                "Running settings unchanged | Stop to apply edits; Start again, then reconnect Minecraft.") | color(tui_tone_color(TuiTone::Modified)));
        } else {
            lines.push_back(paragraph("Stopped | Start uses these values; Save keeps them for next launch.") | color(tui_tone_color(TuiTone::Muted)));
        }
        if (checked && !validation_error.empty()) {
            lines.push_back(paragraph(validation_error) | bold | color(tui_tone_color(TuiTone::Error)));
        }
        lines.push_back(text(""));
        if (category == Connection) {
            lines.push_back(group("Minecraft server"));
            lines.push_back(field("Server address", server_input));
            lines.push_back(field("Server port", server_port_input));
            lines.push_back(text(""));
            lines.push_back(group("Local Minecraft connection"));
            lines.push_back(field("Local port", listen_port_input));
            lines.push_back(field("Listen address", listen_input));
            lines.push_back(text(""));
            lines.push_back(field("Mode", mode_input));
            if (mode == AgentIntercept) {
                lines.push_back(field("Agent socket", agent_input));
                lines.push_back(paragraph("After changing the socket, update Minecraft's JVM argument and restart Minecraft.") |
                    color(tui_tone_color(TuiTone::Muted)));
            }
        } else if (category == Capture) {
            lines.push_back(capture_input->Render());
            if (settings.capture_enabled) {
                lines.push_back(text(""));
                lines.push_back(field("Output file", capture_path_input));
                lines.push_back(field("Payload", payload_input));
                lines.push_back(field("Direction", direction_input));
                lines.push_back(text(""));
                lines.push_back(group("Filters and limits"));
                lines.push_back(field("Packet IDs", packets_input));
                lines.push_back(field("Maximum bytes", limit_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 22));
                lines.push_back(value("Size limit", capture_limit_label(settings.capture_maximum_bytes), TuiTone::Value));
                lines.push_back(paragraph("New files only; existing recordings are never overwritten. Enter exact bytes; 0 is unlimited.") |
                    color(tui_tone_color(TuiTone::Muted)));
            } else {
                lines.push_back(paragraph("Records Play traffic to JSONL after Start. Capture filters do not affect the Workbench packet list.") |
                    color(tui_tone_color(TuiTone::Muted)));
            }
        } else if (category == Logging) {
            lines.push_back(field("Play packet log", log_input));
            lines.push_back(paragraph("F9 Logs: choose packet detail volume. Important omits routine high-volume traffic. Connection messages and errors remain visible.") |
                color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(paragraph("Logging does not change packet capture or retained Workbench history.") | color(tui_tone_color(TuiTone::Muted)));
        }
    }
    auto details = vbox(move(lines));
    if (settings_scroll) {
        details = details | ftxui::focusPosition(0, *settings_scroll);
    }
    settings_document = move(details);
    heading.push_back(settings_document | ftxui::vscroll_indicator | yframe | flex | ftxui::reflect(settings_viewport_area));
    return vbox(move(heading));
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
    constexpr array<string_view, 3> log_values{"all", "important", "none"};
    settings.play_log = log_values[static_cast<size_t>(log_mode)];
}

void TuiConnection::settings_edited() {
    notice.clear();
    notice_error = false;
}

void TuiConnection::load_choices() {
    mode = AgentIntercept;
    if (settings.mode == "relay") {
        mode = Relay;
    } else if (settings.mode == "offline-intercept") {
        mode = OfflineIntercept;
    }
    payload = settings.capture_payload == "metadata" ? MetadataOnly : FullPayload;
    direction = BothDirections;
    if (settings.capture_direction == "c2s") {
        direction = ClientToServer;
    } else if (settings.capture_direction == "s2c") {
        direction = ServerToClient;
    }
    log_mode = 0;
    if (settings.play_log == "important") {
        log_mode = 1;
    } else if (settings.play_log == "none") {
        log_mode = 2;
    }
}

void TuiConnection::load_preferences() {
    if (preferences_access.read) {
        const auto snapshot = preferences_access.read();
        preferences = snapshot.current;
        saved_preferences = snapshot.saved;
        preferences_error = snapshot.error;
    }
    opened_preferences = preferences;
    load_pane();
}

void TuiConnection::load_pane() {
    editing_pane = pane_index;
    pane_title = string(pane_views[static_cast<size_t>(pane_index)].label);
    const auto key = string(pane_views[static_cast<size_t>(pane_index)].key);
    const auto found = preferences.panes.find(key);
    const auto size = found == preferences.panes.end() ? TuiPaneSize{} : found->second;
    pane_width = pane_percent(size.width_percent);
    pane_height = pane_percent(size.height_percent);
}

bool TuiConnection::store_pane() {
    const auto width = parse_tui_pane_percent(pane_width);
    const auto height = parse_tui_pane_percent(pane_height);
    if (!width || !height) {
        notice = string(!width ? "Width: " : "Height: ") + (!width ? width.error() : height.error());
        notice_error = true;
        (!width ? width_input : height_input)->TakeFocus();
        return false;
    }
    const auto key = string(pane_views[static_cast<size_t>(editing_pane)].key);
    if (!*width && !*height) {
        preferences.panes.erase(key);
    } else {
        preferences.panes[key] = {*width, *height};
    }
    return true;
}

bool TuiConnection::preferences_edited() const {
    for (size_t index = 0; index < input_states.size(); ++index) {
        if (input_categories[index] == Appearance && !input_states[index]->ready()) {
            return true;
        }
    }
    const auto key = string(pane_views[static_cast<size_t>(editing_pane)].key);
    const auto found = opened_preferences.panes.find(key);
    const auto size = found == opened_preferences.panes.end() ? TuiPaneSize{} : found->second;
    return preferences != opened_preferences || pane_width != pane_percent(size.width_percent) || pane_height != pane_percent(size.height_percent);
}

bool TuiConnection::category_pending(int selected) const {
    if (selected == Appearance) {
        return preferences_edited();
    }
    for (size_t index = 0; index < input_states.size(); ++index) {
        if (input_categories[index] == selected && !input_states[index]->ready()) {
            return true;
        }
    }
    const auto& baseline = saved_settings ? *saved_settings : initial_settings;
    if (selected == Connection) {
        return settings.server_address != baseline.server_address || settings.server_port != baseline.server_port ||
            settings.listen_address != baseline.listen_address || settings.listen_port != baseline.listen_port ||
            settings.mode != baseline.mode || settings.agent_socket != baseline.agent_socket;
    }
    if (selected == Capture) {
        return settings.capture_enabled != baseline.capture_enabled || settings.capture_path != baseline.capture_path ||
            settings.capture_payload != baseline.capture_payload || settings.capture_direction != baseline.capture_direction ||
            settings.capture_packets != baseline.capture_packets || settings.capture_maximum_bytes != baseline.capture_maximum_bytes;
    }
    return settings.play_log != baseline.play_log;
}

bool TuiConnection::can_discard() const {
    if (category == Appearance) {
        return preferences_edited();
    }
    for (size_t index = 0; index < input_states.size(); ++index) {
        if (input_categories[index] != Appearance && !input_states[index]->ready()) {
            return true;
        }
    }
    return category_pending(Connection) || category_pending(Capture) || category_pending(Logging);
}

string TuiConnection::preferences_status() const {
    if (!saved_preferences) {
        return preferences_edited() ? "Unsaved changes" : "Active values | Not saved";
    }
    const auto key = string(pane_views[static_cast<size_t>(editing_pane)].key);
    const auto found = saved_preferences->panes.find(key);
    const auto size = found == saved_preferences->panes.end() ? TuiPaneSize{} : found->second;
    const bool saved = preferences == *saved_preferences && pane_width == pane_percent(size.width_percent) && pane_height == pane_percent(size.height_percent);
    if (saved) {
        return "Saved | Active";
    }
    return preferences_edited() ? "Unsaved changes | Not applied" : "Active values | Not saved";
}

void TuiConnection::discard_settings() {
    if (category == Appearance) {
        load_preferences();
    } else {
        settings = saved_settings.value_or(initial_settings);
        load_choices();
    }
    for (size_t index = 0; index < input_states.size(); ++index) {
        if ((input_categories[index] == Appearance) == (category == Appearance)) {
            input_states[index]->reset();
        }
    }
    notice = "Edits discarded.";
    notice_error = false;
}

void TuiConnection::reset_category() {
    const auto defaults = default_proxy_settings();
    if (category == Connection) {
        settings.server_address = defaults.server_address;
        settings.server_port = defaults.server_port;
        settings.listen_address = defaults.listen_address;
        settings.listen_port = defaults.listen_port;
        settings.mode = defaults.mode;
        settings.agent_socket = defaults.agent_socket;
    } else if (category == Capture) {
        settings.capture_enabled = defaults.capture_enabled;
        settings.capture_path = defaults.capture_path;
        settings.capture_payload = defaults.capture_payload;
        settings.capture_direction = defaults.capture_direction;
        settings.capture_packets = defaults.capture_packets;
        settings.capture_maximum_bytes = defaults.capture_maximum_bytes;
    } else if (category == Logging) {
        settings.play_log = defaults.play_log;
    } else {
        preferences = TuiPreferences{};
        load_pane();
    }
    load_choices();
    for (size_t index = 0; index < input_states.size(); ++index) {
        if (input_categories[index] == category) {
            input_states[index]->reset();
        }
    }
    notice = "Category defaults restored in the editor. Save to keep them; Discard to undo.";
    notice_error = false;
}

vector<Component> TuiConnection::category_controls() const {
    if (category == Connection) {
        vector<Component> controls{server_input, server_port_input, listen_port_input, listen_input, mode_input};
        if (mode == AgentIntercept) {
            controls.push_back(agent_input);
        }
        return controls;
    }
    if (category == Capture) {
        vector<Component> controls{capture_input};
        if (settings.capture_enabled) {
            controls.insert(controls.end(), {capture_path_input, payload_input, direction_input, packets_input, limit_input});
        }
        return controls;
    }
    if (category == Appearance && preferences_access.save) {
        return {colors_input, pane_input, width_input, height_input};
    }
    if (category == Logging) {
        return {log_input};
    }
    return {};
}

void TuiConnection::start() {
    if (current.state != ProxyConnectionState::Stopped) {
        return;
    }
    if (!validate_settings()) {
        if (page != Page::Settings) {
            configure();
        }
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
    if (category == Appearance) {
        if (!preferences_access.save || !inputs_ready(true) || !store_pane()) {
            return;
        }
        if (preferences_access.read && preferences_access.read().current != opened_preferences) {
            notice = "Workbench preferences changed. Discard these edits to load the current values before saving.";
            notice_error = true;
            return;
        }
        const auto saved = preferences_access.save(preferences);
        notice_error = !saved;
        notice = saved ? "Appearance saved and active." : saved.error();
        if (saved) {
            opened_preferences = preferences;
            saved_preferences = preferences;
            preferences_error.clear();
        }
        return;
    }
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
    if (current.state == ProxyConnectionState::Stopped) {
        notice = "Saved for next launch. Start uses these values.";
    } else if (applied_settings && active_settings_match(settings, *applied_settings)) {
        notice = "Saved. The current connection already uses these values.";
    } else {
        notice = "Saved for next Start. Stop, Start again, then reconnect Minecraft.";
    }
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
    const bool entering_settings = page != Page::Settings && destination == Page::Settings;
    pane_open = false;
    page = destination;
    settings_scroll.reset();
    open_when_ready = false;
    if (page == Page::Settings) {
        if (entering_settings && !preferences_edited()) {
            load_preferences();
        }
        category_menu->TakeFocus();
    } else if (page == Page::Home || page == Page::Help) {
        home_button->TakeFocus();
    }
}

void TuiConnection::home() {
    select_page(Page::Home);
}

void TuiConnection::configure() {
    select_page(Page::Settings);
    category = Connection;
    server_input->TakeFocus();
}

void TuiConnection::stop() {
    access.stop();
    home();
    notice = "Stopped. Configure the server or start again.";
    notice_error = false;
    refresh();
}

bool TuiConnection::key(unsigned char value) {
    settings_scroll.reset();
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
    settings_scroll.reset();
    vector<Component> controls{home_button, navigation_settings_button};
    if (workbench_available()) {
        controls.push_back(workbench_button);
    }
    if (page != Page::Home && current.state != ProxyConnectionState::Stopped) {
        controls.push_back(navigation_stop_button);
    }
    if (page == Page::Settings) {
        controls.push_back(category_menu);
        const auto fields = category_controls();
        controls.insert(controls.end(), fields.begin(), fields.end());
        controls.push_back(save_button);
        if (can_discard()) {
            controls.push_back(discard_button);
        }
        controls.push_back(reset_button);
        if (category != Appearance && access.validate) {
            controls.push_back(validate_button);
        }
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
    if (page == Page::Settings && pane_open && pane_list_area.Contain(mouse->x, mouse->y) &&
        (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown)) {
        pane_list->OnEvent(Event::Mouse(sequence, *mouse));
        return;
    }
    if (page == Page::Settings && settings_viewport_area.Contain(mouse->x, mouse->y) &&
        (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown)) {
        if (!settings_document) {
            return;
        }
        const auto document = settings_document->requirement();
        const int visible = settings_viewport_area.y_max - settings_viewport_area.y_min + 1;
        const int center = (visible - 1) / 2;
        const int maximum = std::max(0, document.min_y - visible);
        const int focus = document.focused.box.y_min + (document.focused.box.y_max - document.focused.box.y_min) / 2;
        const int first = std::clamp(focus - center, 0, maximum);
        const int amount = mouse->button == Mouse::WheelUp ? -3 : 3;
        settings_scroll = std::clamp(first + amount, 0, maximum) + center;
        return;
    }
    if (mouse->button == Mouse::Left && mouse->motion == Mouse::Pressed) {
        settings_scroll.reset();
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
        settings_scroll.reset();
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
