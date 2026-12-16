// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiConnection.hpp"

#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/localization/Localization.hpp"
#include "platform/Files.hpp"

#ifdef _WIN32
#include "ui/WindowsAgentSetup.hpp"
#endif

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
using ftxui::Button;
using ftxui::CatchEvent;
using ftxui::Checkbox;
using ftxui::color;
using ftxui::Component;
using ftxui::dim;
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
using ftxui::Menu;
using ftxui::MenuOption;
using ftxui::Mouse;
using ftxui::paragraph;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::size;
using ftxui::text;
using ftxui::underlined;
using ftxui::vbox;
using ftxui::yframe;
using ftxui::Container::Horizontal;
using ftxui::Container::Vertical;
using ftxui::Dimension::Fixed;
using std::array;
using std::make_shared;
using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

constexpr int LABEL_COLUMNS = 20;
constexpr size_t MINIMUM_CONNECTION_COLUMNS = 60;
constexpr size_t MINIMUM_CONNECTION_ROWS = 18;

string waiting_status(SessionEnd reason) {
    switch (reason) {
        case SessionEnd::DestinationUnavailable:
            return community_messages().text("tui.connection.server_unavailable");
        case SessionEnd::UnsupportedVersion:
            return community_messages().text("tui.connection.unsupported_version");
        case SessionEnd::RegistrationMissing:
            return community_messages().text("tui.connection.missing_registration");
        case SessionEnd::EncryptionRequired:
            return community_messages().text("tui.connection.encryption_required");
        case SessionEnd::LoginTimedOut:
            return community_messages().text("tui.connection.login_timeout");
        case SessionEnd::Disconnected:
            return community_messages().text("tui.connection.disconnected");
        case SessionEnd::None:
            return community_messages().text("tui.connection.listening_waiting_for_minecraft");
    }

    return {};
}

string session_label(const SessionSnapshot& session) {
    if (session.inspecting) {
        return session.connection_label();
    }

    return community_messages().text("tui.model.last_observed_connection", {{"connection", session.connection_label()}});
}

Element field(string label, const Component& component) {
    auto name = paragraph(std::move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) |
                color(tui_tone_color(component->Focused() ? TuiTone::Accent : TuiTone::Muted));
    auto contents = component->Render() | color(tui_tone_color(TuiTone::Data)) | flex;

    if (component->Focused()) {
        name = name | bold;
        contents = contents | underlined;
    }

    return hbox({name, contents});
}

Element value(string label, string contents, TuiTone tone = TuiTone::Data) {
    auto name = paragraph(std::move(label)) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | color(tui_tone_color(TuiTone::Muted));
    auto contents_view = paragraph(terminal_text(contents, MAXIMUM_PANEL_LINE_CHARACTERS)) | color(tui_tone_color(tone)) | flex;

    return hbox({name, contents_view});
}

Element group(string label) {
    return text(std::move(label)) | bold | color(tui_tone_color(TuiTone::Type));
}

Component unavailable(string label) {
    return Renderer([label = std::move(label)] { return text("[" + label + "]") | color(tui_tone_color(TuiTone::Muted)) | dim; });
}

string capture_limit_label(string_view input) {
    std::uint64_t bytes = 0;
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), bytes);

    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size()) {
        return {};
    }

    if (bytes == 0) {
        return community_messages().text("tui.connection.unlimited");
    }

    constexpr array<std::pair<std::uint64_t, string_view>, 3> units{{
        {1073741824, "GiB"},
        {1048576, "MiB"},
        {1024, "KiB"}
    }};

    for (const auto& [scale, unit] : units) {
        if (bytes >= scale) {
            string label = std::to_string(bytes / scale) + " " + string(unit);

            if (bytes % scale != 0) {
                const auto remainder = bytes % scale;
                label = community_messages().text("tui.connection.size_remainder", {{"size", label}}, remainder);
            }

            return label;
        }
    }

    return community_messages().text("tui.connection.bytes", {{"bytes", std::to_string(bytes)}});
}

string mode_label(string_view mode) {
    if (mode == "relay") {
        return community_messages().text("tui.connection.forward_only_encrypted_play_stays_opaque");
    }

    if (mode == "offline-intercept") {
        return community_messages().text("tui.connection.inspection_offline_servers_only");
    }

    return community_messages().text("tui.connection.inspection_java_agent_for_encrypted_play");
}

}

void TuiConnection::build_components() {
    build_navigation();
    build_home();
    build_settings();

    setup_buttons = {
        Button(community_messages().text("tui.connection.configure_server"), [this] { configure(); }, tui_button_style()),
        Button(community_messages().text("tui.connection.start"), [this] { start(); }, tui_button_style()),
        Button(community_messages().text("tui.connection.open_workbench"), [this] { select_page(Page::Workbench); }, tui_button_style()),
        Button(community_messages().text("tui.connection.home"), [this] { home(); }, tui_button_style())
    };
    setup_controls = Horizontal({
        setup_buttons[0],
        Maybe(setup_buttons[1], [this] { return current.state == ProxyConnectionState::Stopped && !settings.server_address.empty(); }),
        Maybe(setup_buttons[2], [this] { return workbench_available(); }),
        setup_buttons[3]
    });
    auto setup_page = Maybe(setup_controls, [this] { return page == Page::Help; });
    auto home_page = Maybe(home_controls, [this] { return page == Page::Home; });
    auto settings_page = Maybe(settings_controls, [this] { return page == Page::Settings; });
    auto controls = Vertical({navigation, home_page, settings_page, setup_page});
    root = Renderer(controls, [this] { return screen_view(); });
}

void TuiConnection::build_navigation() {
    home_button = navigation_button(community_messages().text("tui.connection.f10_home"), Page::Home);
    navigation_settings_button = navigation_button(community_messages().text("tui.connection.f11_settings"), Page::Settings);
    workbench_button = navigation_button(community_messages().text("tui.connection.workbench"), Page::Workbench);

    auto disabled_workbench = Renderer([] { return text(community_messages().text("tui.connection.workbench_2")) | dim; });
    auto enabled_workbench = Maybe(workbench_button, [this] { return workbench_available(); });
    auto unavailable_workbench = Maybe(disabled_workbench, [this] { return !workbench_available(); });

    auto stop_style = tui_button_style();
    stop_style.transform = [](const EntryState& state) {
        return tui_button_label(state, true, true);
    };
    navigation_stop_button = Button(community_messages().text("tui.connection.f12_stop"), [this] { stop(); }, stop_style);
    auto stop_control = Maybe(navigation_stop_button, [this] { return page != Page::Home && current.state != ProxyConnectionState::Stopped; });
    navigation = Horizontal({home_button, navigation_settings_button, enabled_workbench, unavailable_workbench, stop_control});
}

Component TuiConnection::navigation_button(string label, Page destination) {
    auto style = tui_button_style();
    style.transform = [this, destination](const EntryState& state) {
        return tui_button_label(state, page == destination);
    };

    return Button(std::move(label), [this, destination] { select_page(destination); }, style);
}

void TuiConnection::build_home() {
    auto action_style = tui_button_style();
    action_style.transform = [](const EntryState& state) {
        return tui_button_label(state, true);
    };
    start_button = Button(community_messages().text("tui.connection.start"), [this] { start(); }, action_style);

    auto stop_style = tui_button_style();
    stop_style.transform = [](const EntryState& state) {
        return tui_button_label(state, true, true);
    };
    stop_button = Button(community_messages().text("tui.connection.f12_stop"), [this] { stop(); }, stop_style);
    settings_button = Button(community_messages().text("tui.connection.configure"), [this] { configure(); }, tui_button_style());
    help_button = Button(community_messages().text("tui.connection.setup_help"), [this] { select_page(Page::Help); }, tui_button_style());
    capture_button = Button(
        community_messages().text("tui.connection.open_capture"),
        [this] {
            captures->open(settings.capture_path);
            select_page(Page::Capture);
        },
        tui_button_style());
    quit_button = Button(community_messages().text("tui.connection.quit"), [this] { quit = true; }, tui_button_style());
    scripts_button = Button(community_messages().text("tui.workspace.f6_scripts"), [this] { show_scripts(); }, tui_button_style());
    home_workbench_button = Button(community_messages().text("tui.connection.open_workbench"), [this] { select_page(Page::Workbench); }, tui_button_style());

    const auto can_start = [this] {
        return current.state == ProxyConnectionState::Stopped && !settings.server_address.empty();
    };
    const auto can_stop = [this] {
        return current.state != ProxyConnectionState::Stopped;
    };
    auto start_control = Maybe(start_button, can_start);
    auto stop_control = Maybe(stop_button, can_stop);
    auto disabled_start = Maybe(unavailable(community_messages().text("tui.connection.start_disabled")), [this, can_start] { return current.state == ProxyConnectionState::Stopped && !can_start(); });
    auto workbench = Maybe(home_workbench_button, [this] { return workbench_available(); });
    auto scripts = Maybe(scripts_button, [this] { return open_scripts && !workbench_available(); });
    auto primary = Horizontal({start_control, disabled_start, stop_control, workbench, scripts, settings_button});

    auto primary_view = Renderer(primary, [this, can_start, disabled_start] {
        vector<Component> buttons;
        vector<string> labels;

        if (current.state == ProxyConnectionState::Stopped) {
            buttons.push_back(can_start() ? start_button : disabled_start);
            labels.push_back(can_start() ? community_messages().text("tui.connection.start") : community_messages().text("tui.connection.start_disabled"));
        } else {
            buttons.push_back(stop_button);
            labels.push_back(community_messages().text("tui.connection.f12_stop"));
        }

        if (workbench_available()) {
            buttons.push_back(home_workbench_button);
            labels.push_back(community_messages().text("tui.connection.open_workbench"));
        } else if (open_scripts) {
            buttons.push_back(scripts_button);
            labels.push_back(community_messages().text("tui.workspace.f6_scripts"));
        }

        buttons.push_back(settings_button);
        labels.push_back(community_messages().text("tui.connection.configure"));

        return tui_button_rows(buttons, labels, mouse_columns);
    });

    auto secondary = Horizontal({capture_button, help_button, quit_button});
    auto secondary_view = Renderer(secondary, [this] {
        return tui_button_rows({capture_button, help_button, quit_button}, {community_messages().text("tui.connection.open_capture"), community_messages().text("tui.connection.setup_help"), community_messages().text("tui.connection.quit")}, mouse_columns);
    });

    home_controls = Renderer(Vertical({primary_view, secondary_view}), [this, primary_view, secondary_view] {
        if (mouse_columns >= 100) {
            return hbox({primary_view->Render(), text("    "), secondary_view->Render()});
        }

        return vbox({primary_view->Render(), secondary_view->Render()});
    });
}

Component TuiConnection::input(string& contents, string placeholder, SettingsCategory category) {
    auto style = InputOption::Default();
    style.multiline = false;
    auto component = Input(&contents, std::move(placeholder), style);
    auto state = make_shared<TuiTextInput>();
    input_states.push_back(state);
    auto control = CatchEvent(component, [this, &contents, component, state](Event event) { return input_event(component, contents, *state, event); });
    inputs.push_back(control);
    input_categories.push_back(category);

    return control;
}

void TuiConnection::build_settings() {
    server_input = input(settings.server_address, "mc.example.net:25570");
    server_port_input = input(settings.server_port, community_messages().text("tui.connection.server_port"), Advanced);
    listen_input = input(settings.listen_address, community_messages().text("tui.connection.local_ip_address"), Advanced);
    listen_port_input = input(settings.listen_port, community_messages().text("tui.connection.automatic"), Advanced);
    agent_input = input(settings.agent_socket, community_messages().text("tui.connection.automatic"), Advanced);
    capture_path_input = input(settings.capture_path, community_messages().text("tui.connection.new_jsonl_file_path"), Capture);
    packets_input = input(settings.capture_packets, community_messages().text("tui.connection.all_or_comma_separated_packet_ids"), Capture);
    limit_input = input(settings.capture_maximum_bytes, community_messages().text("tui.connection.maximum_bytes_0_is_unlimited"), Capture);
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
    choice_style.on_change = [this] {
        settings_edited();
    };
    mode_input = Menu(&modes, &mode, choice_style);
    payload_input = Menu(&payloads, &payload, choice_style);
    direction_input = Menu(&directions, &direction, choice_style);
    log_input = Menu(&log_modes, &log_mode, choice_style);
    auto language_style = choice_style;
    language_style.on_change = [this] {
        preferences.language = languages[static_cast<size_t>(language_index)];
        settings_edited();
    };
    language_style.on_enter = language_style.on_change;
    language_input = Menu(&languages, &language_index, language_style);

    auto capture_style = ftxui::CheckboxOption::Simple();
    capture_style.on_change = [this] {
        capture_input->TakeFocus();
        settings_edited();
    };
    capture_input = Checkbox(community_messages().text("tui.connection.record_play_packets"), &settings.capture_enabled, capture_style);

    auto color_style = ftxui::CheckboxOption::Simple();
    color_style.on_change = [this] {
        colors_input->TakeFocus();
        settings_edited();
    };
    colors_input = Checkbox(community_messages().text("tui.connection.packet_family_colors"), &preferences.packet_colors, color_style);

    auto pane_style = MenuOption::Vertical();
    pane_style.entries_option.transform = [](const EntryState& state) {
        return tui_button_label(state, state.active);
    };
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
        if (
            event.is_mouse() &&
            event.mouse().button == Mouse::Left &&
            event.mouse().motion == Mouse::Pressed &&
            pane_list_area.Contain(event.mouse().x, event.mouse().y)
        ) {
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
        } }, tui_button_style());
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

    validate_button = Button(community_messages().text("tui.connection.check"), [this] { validate_settings(); }, tui_button_style());
    save_button = Button(community_messages().text("tui.connection.save_settings"), [this] { save(); }, tui_button_style());
    discard_button = Button(community_messages().text("tui.connection.discard"), [this] { discard_settings(); }, tui_button_style());
    reset_button = Button(community_messages().text("tui.connection.defaults"), [this] { reset_category(); }, tui_button_style());
    auto check = Maybe(validate_button, [this] { return category != Appearance && static_cast<bool>(access.validate); });
    auto discard = Maybe(discard_button, [this] { return can_discard(); });
    auto disabled_discard = Maybe(unavailable(community_messages().text("tui.connection.discard")), [this] { return !can_discard(); });
    auto action_controls = Horizontal({save_button, discard, disabled_discard, reset_button, check});
    settings_actions = Renderer(action_controls, [this, disabled_discard] {
        vector<Component> buttons{save_button, can_discard() ? discard_button : disabled_discard, reset_button};
        vector<string> labels{community_messages().text("tui.connection.save_settings"), community_messages().text("tui.connection.discard"), community_messages().text("tui.connection.defaults")};

        if (category != Appearance && access.validate) {
            buttons.push_back(validate_button);
            labels.push_back(community_messages().text("tui.connection.check"));
        }

        return tui_button_rows(buttons, labels, mouse_columns);
    });

    auto connection_fields = Vertical({server_input, mode_input});
    auto advanced_fields = Vertical({
        server_port_input,
        listen_port_input,
        listen_input,
        Maybe(agent_input, [this] { return mode == AgentIntercept; })
    });
    auto capture_fields = Vertical({
        capture_input,
        Maybe(Vertical({capture_path_input, payload_input, direction_input, packets_input, limit_input}), &settings.capture_enabled)
    });
    auto appearance_fields = Vertical({colors_input, pane_input, width_input, height_input, language_input});
    settings_controls = Vertical({category_menu, Maybe(connection_fields, [this] { return category == Connection; }),
                                  Maybe(advanced_fields, [this] { return category == Advanced; }),
                                  Maybe(capture_fields, [this] { return category == Capture; }),
                                  Maybe(appearance_fields, [this] { return category == Appearance && static_cast<bool>(preferences_access.save); }),
                                  Maybe(log_input, [this] { return category == Logging; }), settings_actions});
}

string TuiConnection::render(size_t columns, size_t rows) {
    update_choices();

    if (page == Page::Capture) {
        return captures->render(columns + 1, rows);
    }

    mouse_columns = 0;
    mouse_rows = 0;

    if (columns < MINIMUM_CONNECTION_COLUMNS - 1 || rows < MINIMUM_CONNECTION_ROWS) {
        return community_messages().text("tui.resize", {{"columns", std::to_string(MINIMUM_CONNECTION_COLUMNS)}, {"rows", std::to_string(MINIMUM_CONNECTION_ROWS)}});
    }

    columns = std::min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = std::min(rows, MAXIMUM_TERMINAL_ROWS);
    mouse_columns = columns;
    mouse_rows = rows;
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());

    return screen.ToString();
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
        contents.push_back(paragraph(category == Appearance ? community_messages().text("tui.connection.save_discard_appearance_only_defaults_all_appearance") : community_messages().text("tui.connection.save_discard_connection_capture_logging_defaults_current_category")) | color(tui_tone_color(TuiTone::Muted)));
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
                              ? community_messages().text("tui.connection.tab_shift_tab_focus_enter_select")
                              : community_messages().text("tui.connection.tab_shift_tab_focus_arrows_choose_enter_space_select")) |
                     color(tui_tone_color(TuiTone::Muted));
    contents.push_back(shortcuts);

    return tui_shell(vbox(std::move(contents)));
}

Element TuiConnection::navigation_view() {
    string state = community_messages().text("tui.connection.stopped");

    if (current.state == ProxyConnectionState::Starting) {
        state = community_messages().text("tui.connection.starting_2");
    } else if (current.state == ProxyConnectionState::Listening) {
        state = community_messages().text("tui.connection.listening");
    }

    if (current.state != ProxyConnectionState::Stopped) {
        state += community_messages().text("tui.connection.server", {{"server_endpoint", server_endpoint()}});
    }

    auto brand = text(" m1tmc " M1TMC_VERSION " ") | bold | color(tui_tone_color(TuiTone::Accent));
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

Element TuiConnection::home_view() {
    const bool running = current.state != ProxyConnectionState::Stopped;
    const string server = server_endpoint();
    string active_mode = settings.mode;

    if (running && !current.mode.empty()) {
        active_mode = current.mode;
    }

    string capture = settings.capture_enabled ? community_messages().text("tui.connection.configured", {{"settings_capture_path", settings.capture_path}}) : community_messages().text("tui.connection.off");

    if (running) {
        capture = current.capture.empty() ? community_messages().text("tui.connection.off") : current.capture;

        if (current.state == ProxyConnectionState::Starting && capture != community_messages().text("tui.connection.off")) {
            capture = community_messages().text("tui.connection.pending", {{"capture", capture}});
        }
    }

    Elements connection_lines{
        group(community_messages().text("tui.connection.connection")),
        value(community_messages().text("tui.connection.minecraft_server"), server, TuiTone::Field),
        value(community_messages().text("tui.connection.join_from_minecraft"), join_address(), TuiTone::Accent),
        value(community_messages().text("tui.connection.mode"), mode_label(active_mode), TuiTone::Type)
    };
    Elements lines{group(community_messages().text("tui.connection.session"))};

    if (running && session && connections > 1) {
        lines.push_back(value(community_messages().text("tui.connection.active_connections"), community_messages().text("tui.clients", {}, connections), TuiTone::Value));
    }

    if (running && session) {
        const auto tone = session->inspecting && session->state == ProtocolState::Play ? TuiTone::Value : TuiTone::Modified;
        lines.push_back(value(community_messages().text("tui.connection.minecraft_session"), "#" + std::to_string(session->number) + " | " + session_label(*session), tone));

        if (!session->inspecting) {
            const auto relay = session->wire_encrypted ? community_messages().text("tui.connection.forward_only_encrypted_traffic_is_opaque") : community_messages().text("tui.model.relay_only_current_phase_unavailable");
            lines.push_back(value(community_messages().text("tui.connection.inspection"), relay, TuiTone::Muted));
        }
    } else {
        const bool waiting = current.state == ProxyConnectionState::Listening && !connections;
        const auto status = waiting ? waiting_status(current.last_session_end) : community_messages().text("tui.no_client");
        const bool failed = waiting && current.last_session_end != SessionEnd::None && current.last_session_end != SessionEnd::Disconnected;
        const auto label = connections ? community_messages().text("tui.connection.tab_selects_in_workbench", {{"connections", community_messages().text("tui.clients", {}, connections)}}) : status;
        lines.push_back(value(community_messages().text("tui.connection.minecraft_session"), label, failed ? TuiTone::Error : TuiTone::Muted));
    }

    lines.push_back(value(community_messages().text("tui.connection.capture"), capture, current.state == ProxyConnectionState::Listening && capture != community_messages().text("tui.connection.off") ? TuiTone::Value : TuiTone::Muted));
    string configuration = settings_status();

    if (running && applied_settings) {
        configuration += active_settings_match(settings, *applied_settings) ? community_messages().text("tui.connection.active") : community_messages().text("tui.connection.restart_required");
    }

    connection_lines.push_back(value(community_messages().text("tui.connection.settings"), configuration, TuiTone::Muted));
    Element overview;

    if (mouse_columns >= 110) {
        const auto left_columns = static_cast<int>((mouse_columns - 3) / 2);
        overview = hbox({vbox(std::move(connection_lines)) | size(ftxui::WIDTH, ftxui::EQUAL, left_columns), text("   "), vbox(std::move(lines)) | flex});
    } else {
        connection_lines.push_back(text(""));
        connection_lines.insert(connection_lines.end(), lines.begin(), lines.end());
        overview = vbox(std::move(connection_lines));
    }

    return vbox({
        paragraph(community_messages().text("tui.home_title")) | bold | color(tui_tone_color(TuiTone::Accent)),
        separator() | dim,
        text(""),
        overview,
        text(""),
        home_controls->Render(),
        filler()
    }) |
           yframe | flex;
}

Element TuiConnection::help_view() {
    const bool running = current.state != ProxyConnectionState::Stopped;
    const auto active_mode = running && !current.mode.empty() ? current.mode : settings.mode;
    const auto server = server_endpoint();
    Elements lines{
        text(community_messages().text("tui.connection.first_connection")) | bold | color(tui_tone_color(TuiTone::Accent)),
        separator() | dim,
        group(community_messages().text("tui.connection.1_configure_the_server")),
        value(community_messages().text("tui.connection.minecraft_server"), server, TuiTone::Field),
        group(community_messages().text("tui.connection.2_prepare_minecraft")),
        value(community_messages().text("tui.connection.connection_mode"), mode_label(active_mode), TuiTone::Type)
    };

    if (active_mode == "agent-intercept") {
        lines.push_back(value(community_messages().text("tui.connection.agent_jar"), "share/m1tmc/m1tmc-agent.jar", TuiTone::Field));
        lines.push_back(text(community_messages().text("tui.connection.jvm_argument_use_the_jar_s_absolute_path")) | color(tui_tone_color(TuiTone::Muted)));
        lines.push_back(text("-javaagent:\"ABSOLUTE_PATH_TO/m1tmc-agent.jar\"") | color(tui_tone_color(TuiTone::Accent)));
        lines.push_back(text(community_messages().text("tui.connection.restart_minecraft_use_the_same_os_user_as_m1tmc")) | color(tui_tone_color(TuiTone::Muted)));
        const auto socket = running && !current.agent_socket.empty() ? current.agent_socket : settings.agent_socket;
        const auto default_socket = default_agent_socket().u8string();

#ifdef _WIN32
        const auto warning = windows_agent_setup_warning(std::u8string(socket.begin(), socket.end()));
        if (!warning.empty()) {
            lines.push_back(paragraph(warning) | color(tui_tone_color(TuiTone::Error)));
        }
#endif
        if (socket.empty() && default_socket.empty()) {
            lines.push_back(text(community_messages().text("tui.connection.set_agent_socket_in_settings_connection")) | color(tui_tone_color(TuiTone::Error)));
        } else if (!socket.empty() && socket != string(default_socket.begin(), default_socket.end())) {
            lines.push_back(paragraph("-Dm1tmc.agent.socket=\"" + terminal_text(socket, MAXIMUM_INPUT_CHARACTERS) + "\"") | color(tui_tone_color(TuiTone::Field)));
        }
    } else {
        lines.push_back(text(active_mode == "relay" ? community_messages().text("tui.connection.no_java_agent_encrypted_traffic_is_forwarded_not_inspected") : community_messages().text("tui.connection.no_java_agent_use_a_server_configured_for_offline")) | color(tui_tone_color(TuiTone::Muted)));
    }

    lines.push_back(group(community_messages().text("tui.connection.3_start_then_join_minecraft")));
    lines.push_back(value(community_messages().text("tui.connection.direct_connection"), join_address(), TuiTone::Accent));
    lines.push_back(value(community_messages().text("tui.connection.minecraft_session"), running && session ? session_label(*session) : community_messages().text("tui.connection.no_selected_client_session")));
    lines.push_back(setup_controls->Render());
    lines.push_back(text(community_messages().text("tui.connection.f9_logs_failures_f8_status_readme_md_launcher_socket")) | color(tui_tone_color(TuiTone::Muted)));

    return vbox(std::move(lines)) | yframe | flex;
}

Element TuiConnection::settings_view() {
    const bool appearance = category == Appearance;
    const bool checked = checked_settings && settings == *checked_settings;
    const bool pending = appearance ? preferences_edited() : !saved_settings || settings != *saved_settings;
    TuiTone status_tone = pending ? TuiTone::Modified : TuiTone::Muted;

    if (checked && !appearance) {
        status_tone = validation_error.empty() ? TuiTone::Value : TuiTone::Error;
    }
    Elements heading{
        hbox({text(appearance ? community_messages().text("tui.connection.settings_appearance") : community_messages().text("tui.connection.settings_startup")) | bold | color(tui_tone_color(TuiTone::Accent)), text(appearance ? preferences_status() : settings_status()) | color(tui_tone_color(status_tone))}),
        category_menu->Render()
    };
    Elements lines{text("")};

    if (appearance) {
        lines.push_back(paragraph(community_messages().text("tui.connection.save_applies_appearance_now_and_on_future_launches")) | color(tui_tone_color(TuiTone::Muted)));

        if (!preferences_access.save) {
            lines.push_back(paragraph(community_messages().text("tui.connection.workbench_preferences_are_unavailable_in_this_view")) | color(tui_tone_color(TuiTone::Error)));
        } else {
            lines.push_back(text(""));
            lines.push_back(group(community_messages().text("tui.connection.colors")));
            lines.push_back(colors_input->Render());
            const char* no_color = std::getenv("NO_COLOR");

            if (no_color && *no_color) {
                lines.push_back(text(community_messages().text("tui.connection.no_color_currently_overrides_packet_colors")) | color(tui_tone_color(TuiTone::Modified)));
            }

            lines.push_back(text(""));
            lines.push_back(group(community_messages().text("tui.connection.pane_proportions")));
            lines.push_back(hbox({
                text(community_messages().text("tui.connection.workspace")) | size(ftxui::WIDTH, ftxui::EQUAL, LABEL_COLUMNS) | color(tui_tone_color(TuiTone::Muted)),
                pane_input->Render() | size(ftxui::WIDTH, ftxui::LESS_THAN, 29)
            }));
            lines.push_back(field(community_messages().text("tui.connection.left_pane_width"), width_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 8));
            lines.push_back(field(community_messages().text("tui.connection.top_pane_height"), height_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 8));
            lines.push_back(paragraph(community_messages().text("tui.connection.10_90_or_auto_width_for_side_by_side")) | color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(paragraph(community_messages().text("tui.connection.dragging_a_workbench_divider_saves_its_proportions_immediately")) | color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(text(""));
            lines.push_back(group(community_messages().text("tui.connection.language")));
            lines.push_back(value(community_messages().text("tui.connection.active_language"), community_messages().language()));
            lines.push_back(value(community_messages().text("tui.connection.next_launch_language"), preferences.language));
            lines.push_back(field(community_messages().text("tui.connection.available_languages"), language_input));

            if (std::ranges::find(languages, preferences.language) == languages.end()) {
                lines.push_back(paragraph(community_messages().text("tui.connection.saved_language_unavailable")) | color(tui_tone_color(TuiTone::Modified)));
            }

            lines.push_back(paragraph(community_messages().text("tui.connection.language_precedence")) | color(tui_tone_color(TuiTone::Muted)));

            if (!preferences_error.empty()) {
                lines.push_back(paragraph(preferences_error) | color(tui_tone_color(TuiTone::Error)));
            }
        }
    } else {
        if (current.state != ProxyConnectionState::Stopped) {
            lines.push_back(paragraph(applied_settings && active_settings_match(settings, *applied_settings) ? community_messages().text("tui.connection.running_with_these_settings") : community_messages().text("tui.connection.running_settings_unchanged_stop_to_apply_edits_start_again")) | color(tui_tone_color(TuiTone::Modified)));
        } else {
            lines.push_back(paragraph(community_messages().text("tui.connection.stopped_start_uses_these_values_save_keeps_them_for")) | color(tui_tone_color(TuiTone::Muted)));
        }

        if (checked && !validation_error.empty()) {
            lines.push_back(paragraph(validation_error) | bold | color(tui_tone_color(TuiTone::Error)));
        }

        lines.push_back(text(""));

        if (category == Connection) {
            lines.push_back(field(community_messages().text("tui.connection.server_address"), server_input));
            lines.push_back(text(""));
            lines.push_back(field(community_messages().text("tui.connection.mode"), mode_input));
            lines.push_back(text(""));
            const auto description = mode == AgentIntercept ? community_messages().text("tui.connection.online_help") :
                mode == Relay ? community_messages().text("tui.connection.no_java_agent_encrypted_traffic_is_forwarded_not_inspected") :
                community_messages().text("tui.connection.no_java_agent_use_a_server_configured_for_offline");
            lines.push_back(paragraph(description) | color(tui_tone_color(TuiTone::Field)));
        } else if (category == Advanced) {
            lines.push_back(field(community_messages().text("tui.connection.server_port"), server_port_input));
            lines.push_back(text(""));
            lines.push_back(group(community_messages().text("tui.connection.local_minecraft_connection")));
            lines.push_back(field(community_messages().text("tui.connection.local_port"), listen_port_input));
            lines.push_back(field(community_messages().text("tui.connection.listen_address"), listen_input));
            lines.push_back(paragraph(community_messages().text("tui.connection.automatic_port_help")) | color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(text(""));

            if (mode == AgentIntercept) {
                lines.push_back(field(community_messages().text("tui.connection.agent_socket"), agent_input));
                lines.push_back(paragraph(community_messages().text("tui.connection.after_changing_the_socket_update_minecraft_s_jvm_argument")) | color(tui_tone_color(TuiTone::Muted)));
            }
        } else if (category == Capture) {
            lines.push_back(capture_input->Render());

            if (settings.capture_enabled) {
                lines.push_back(text(""));
                lines.push_back(field(community_messages().text("tui.connection.output_file"), capture_path_input));
                lines.push_back(field(community_messages().text("tui.connection.payload"), payload_input));
                lines.push_back(field(community_messages().text("tui.connection.direction"), direction_input));
                lines.push_back(text(""));
                lines.push_back(group(community_messages().text("tui.connection.filters_and_limits")));
                lines.push_back(field(community_messages().text("tui.connection.packet_ids"), packets_input));
                lines.push_back(field(community_messages().text("tui.connection.maximum_bytes"), limit_input) | size(ftxui::WIDTH, ftxui::LESS_THAN, LABEL_COLUMNS + 22));
                lines.push_back(value(community_messages().text("tui.connection.size_limit"), capture_limit_label(settings.capture_maximum_bytes), TuiTone::Value));
                lines.push_back(paragraph(community_messages().text("tui.connection.new_files_only_existing_recordings_are_never_overwritten_enter")) |
                                color(tui_tone_color(TuiTone::Muted)));
            } else {
                lines.push_back(paragraph(community_messages().text("tui.connection.records_play_traffic_to_jsonl_after_start_capture_filters")) | color(tui_tone_color(TuiTone::Muted)));
            }
        } else if (category == Logging) {
            lines.push_back(field(community_messages().text("tui.connection.play_packet_log"), log_input));
            lines.push_back(paragraph(community_messages().text("tui.connection.f9_logs_choose_packet_detail_volume_important_omits_routine")) | color(tui_tone_color(TuiTone::Muted)));
            lines.push_back(paragraph(community_messages().text("tui.connection.logging_does_not_change_packet_capture_or_retained_workbench")) | color(tui_tone_color(TuiTone::Muted)));
        }
    }

    auto details = vbox(std::move(lines));

    if (settings_scroll) {
        details = details | ftxui::focusPosition(0, *settings_scroll);
    }

    settings_document = std::move(details);
    heading.push_back(settings_document | ftxui::vscroll_indicator | yframe | flex | ftxui::reflect(settings_viewport_area));

    return vbox(std::move(heading));
}

}
