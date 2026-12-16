// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiConnection.hpp"

#include "ui/localization/Localization.hpp"

#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/components/TuiLayout.hpp"

#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace m1tmc {

using ftxui::Component;
using ftxui::Event;
using ftxui::Mouse;
using std::array;
using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

string pane_percent(std::optional<size_t> percent) {
    return percent ? std::to_string(*percent) : "auto";
}

}

bool TuiConnection::active_settings_match(const ProxySettings& left, const ProxySettings& right) {
    if (
        left.server_address != right.server_address ||
        left.server_port != right.server_port ||
        left.listen_address != right.listen_address ||
        left.listen_port != right.listen_port ||
        left.mode != right.mode ||
        left.play_log != right.play_log ||
        left.capture_enabled != right.capture_enabled
    ) {
        return false;
    }

    if (left.mode == "agent-intercept" && left.agent_socket != right.agent_socket) {
        return false;
    }

    if (!left.capture_enabled) {
        return true;
    }

    return left.capture_path == right.capture_path &&
        left.capture_payload == right.capture_payload &&
        left.capture_direction == right.capture_direction &&
        left.capture_packets == right.capture_packets &&
        left.capture_maximum_bytes == right.capture_maximum_bytes;
}

TuiConnection::TuiConnection(ProxyConnectionAccess access, TuiPreferencesAccess preferences_access, std::function<void()> open_scripts)
    : access(std::move(access)), settings(this->access.settings), initial_settings(settings), preferences_access(std::move(preferences_access)), open_scripts(std::move(open_scripts)), notice(this->access.message) {
    captures = std::make_unique<TuiCaptureFiles>(CaptureInspectionOptions{}, true);
    notice_error = !notice.empty();

    if (this->access.settings_saved) {
        saved_settings = settings;
        checked_settings = settings;
    }

    for (const auto& view : TUI_PANE_VIEWS) {
        if (view.supports_panes) {
            pane_views.push_back(view);
            pane_labels.push_back(community_messages().text(view.label_key));
        }
    }

    load_choices();
    load_preferences();
    build_components();
    refresh();
}

TuiConnection::~TuiConnection() = default;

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

string TuiConnection::server_endpoint() const {
    if (current.state != ProxyConnectionState::Stopped) {
        if (!current.server.empty()) {
            return current.server;
        }

        if (applied_settings) {
            return applied_settings->server_address;
        }
    }

    return settings.server_address.empty() ? community_messages().text("tui.connection.not_configured") : settings.server_address;
}

string TuiConnection::join_address() const {
    if (current.state != ProxyConnectionState::Listening || current.listen.empty()) {
        return community_messages().text("tui.connection.start_for_join_address");
    }

    if (current.listen.starts_with("0.0.0.0:")) {
        return "127.0.0.1" + current.listen.substr(7);
    }
    if (current.listen.starts_with("[::]:")) {
        return "[::1]" + current.listen.substr(4);
    }

    return current.listen;
}

string TuiConnection::settings_status() const {
    string status = community_messages().text("tui.connection.not_saved");

    if (saved_settings) {
        status = settings == *saved_settings ? community_messages().text("tui.connection.saved") : community_messages().text("tui.connection.unsaved_changes");
    }

    if (checked_settings && settings == *checked_settings) {
        status += validation_error.empty() ? community_messages().text("tui.connection.valid_inputs") : community_messages().text("tui.connection.invalid_inputs");
    }

    return status;
}

void TuiConnection::update_choices() {
    constexpr array<string_view, 3> mode_values{"agent-intercept", "relay", "offline-intercept"};
    constexpr array<string_view, 3> direction_values{"both", "c2s", "s2c"};
    constexpr array<string_view, 3> log_values{"all", "important", "none"};

    settings.mode = mode_values[static_cast<size_t>(mode)];
    settings.capture_payload = "full";

    if (payload == MetadataOnly) {
        settings.capture_payload = "metadata";
    }

    settings.capture_direction = direction_values[static_cast<size_t>(direction)];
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
    const auto directory = preferences_access.file.empty() ? std::filesystem::path{} : preferences_access.file.parent_path() / "translations";
    languages = Localization::available_languages(directory);
    const auto selected = std::ranges::find(languages, preferences.language);

    language_index = selected == languages.end() ? 0 : static_cast<int>(selected - languages.begin());

    load_pane();
}

void TuiConnection::load_pane() {
    editing_pane = pane_index;
    pane_title = community_messages().text(pane_views[static_cast<size_t>(pane_index)].label_key);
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
        notice = string(!width ? community_messages().text("tui.connection.width") : community_messages().text("tui.connection.height")) + (!width ? width.error() : height.error());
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

    return preferences != opened_preferences ||
        pane_width != pane_percent(size.width_percent) ||
        pane_height != pane_percent(size.height_percent);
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
        return settings.server_address != baseline.server_address || settings.mode != baseline.mode;
    }

    if (selected == Advanced) {
        return settings.server_port != baseline.server_port ||
            settings.listen_address != baseline.listen_address ||
            settings.listen_port != baseline.listen_port ||
            settings.agent_socket != baseline.agent_socket;
    }

    if (selected == Capture) {
        return settings.capture_enabled != baseline.capture_enabled ||
            settings.capture_path != baseline.capture_path ||
            settings.capture_payload != baseline.capture_payload ||
            settings.capture_direction != baseline.capture_direction ||
            settings.capture_packets != baseline.capture_packets ||
            settings.capture_maximum_bytes != baseline.capture_maximum_bytes;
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

    return category_pending(Connection) || category_pending(Advanced) || category_pending(Capture) || category_pending(Logging);
}

string TuiConnection::preferences_status() const {
    if (!saved_preferences) {
        return preferences_edited() ? community_messages().text("tui.connection.unsaved_changes") : community_messages().text("tui.connection.active_values_not_saved");
    }

    const auto key = string(pane_views[static_cast<size_t>(editing_pane)].key);
    const auto found = saved_preferences->panes.find(key);
    const auto size = found == saved_preferences->panes.end() ? TuiPaneSize{} : found->second;
    const bool saved = preferences == *saved_preferences &&
        pane_width == pane_percent(size.width_percent) &&
        pane_height == pane_percent(size.height_percent);

    if (saved && preferences.language != community_messages().language()) {
        return community_messages().text("tui.connection.language_pending");
    }

    if (saved) {
        return community_messages().text("tui.connection.saved_active");
    }

    return preferences_edited() ? community_messages().text("tui.connection.unsaved_changes_not_applied") : community_messages().text("tui.connection.active_values_not_saved");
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

    notice = community_messages().text("tui.connection.edits_discarded");
    notice_error = false;
}

void TuiConnection::reset_category() {
    const auto defaults = default_proxy_settings();

    if (category == Connection) {
        settings.server_address = defaults.server_address;
        settings.mode = defaults.mode;
    } else if (category == Advanced) {
        settings.server_port = defaults.server_port;
        settings.listen_address = defaults.listen_address;
        settings.listen_port = defaults.listen_port;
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
        language_index = 0;
        load_pane();
    }

    load_choices();

    for (size_t index = 0; index < input_states.size(); ++index) {
        if (input_categories[index] == category) {
            input_states[index]->reset();
        }
    }

    notice = community_messages().text("tui.connection.category_defaults_restored_in_the_editor_save_to_keep");
    notice_error = false;
}

vector<Component> TuiConnection::category_controls() const {
    if (category == Connection) {
        return {server_input, mode_input};
    }

    if (category == Advanced) {
        vector<Component> controls{server_port_input, listen_port_input, listen_input};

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
        return {colors_input, pane_input, width_input, height_input, language_input};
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
    notice = community_messages().text("tui.connection.starting");
    refresh();
}

void TuiConnection::save() {
    if (category == Appearance) {
        if (!preferences_access.save || !inputs_ready(true) || !store_pane()) {
            return;
        }

        if (preferences_access.read && preferences_access.read().current != opened_preferences) {
            notice = community_messages().text("tui.connection.workbench_preferences_changed_discard_these_edits_to_load_the");
            notice_error = true;

            return;
        }

        const auto saved = preferences_access.save(preferences);
        notice_error = !saved;
        notice = saved ? community_messages().text("tui.connection.appearance_saved_and_active") : saved.error();

        if (saved) {
            opened_preferences = preferences;
            saved_preferences = preferences;
            preferences_error.clear();

            if (preferences.language != community_messages().language()) {
                notice = community_messages().text("tui.connection.language_saved");
            }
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
        notice = community_messages().text("tui.connection.saved_for_next_launch_start_uses_these_values");
    } else if (applied_settings && active_settings_match(settings, *applied_settings)) {
        notice = community_messages().text("tui.connection.saved_the_current_connection_already_uses_these_values");
    } else {
        notice = community_messages().text("tui.connection.saved_for_next_start_stop_start_again_then_reconnect");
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
    session = std::move(selected_session);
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

    const bool was_listening = workbench_available();
    current = snapshot;

    if (current.state == ProxyConnectionState::Stopped) {
        applied_settings.reset();
    }

    if (open_when_ready && workbench_available()) {
        page = Page::Workbench;
        open_when_ready = false;
    }

    if (page == Page::Workbench && was_listening && !workbench_available()) {
        home();
    }
}

bool TuiConnection::workbench_available() const {
    return current.state == ProxyConnectionState::Listening;
}

bool TuiConnection::workspace_visible() const {
    return page == Page::Workbench;
}

void TuiConnection::show_scripts() {
    if (page != Page::Home || !open_scripts) {
        return;
    }

    page = Page::Workbench;
    open_scripts();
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
    notice = community_messages().text("tui.connection.stopped_configure_the_server_or_start_again");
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
        } else if (open_scripts) {
            controls.push_back(scripts_button);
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

void TuiConnection::resume_workbench() {
    quit = false;
    open_when_ready = false;
    page = Page::Workbench;
}

void TuiConnection::mouse_event(string_view sequence) {
    auto mouse = decode_terminal_mouse(sequence, mouse_columns, mouse_rows);

    if (!mouse) {
        return;
    }

    if (
        page == Page::Settings &&
        pane_open &&
        pane_list_area.Contain(mouse->x, mouse->y) &&
        (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown)
    ) {
        pane_list->OnEvent(Event::Mouse(sequence, *mouse));

        return;
    }

    if (
        page == Page::Settings &&
        settings_viewport_area.Contain(mouse->x, mouse->y) &&
        (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown)
    ) {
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
    if (page == Page::Home && sequence == "\x1b[17~") {
        show_scripts();
    } else if (page == Page::Capture) {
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

}
