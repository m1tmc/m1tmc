// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/localization/Localization.hpp"

#include "control/ProxyConnection.hpp"
#include "control/SessionSnapshot.hpp"
#include "ui/components/TuiTextInput.hpp"
#include "ui/TuiPreferences.hpp"

#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace m1tmc {

class TuiCaptureFiles;

class TuiConnection {
public:
    static constexpr std::size_t NAVIGATION_ROWS = 2;

    explicit TuiConnection(ProxyConnectionAccess access, TuiPreferencesAccess preferences_access = {}, std::function<void()> open_scripts = {});
    ~TuiConnection();
    void refresh(std::optional<SessionSnapshot> session = {}, std::size_t connections = 0);
    bool workspace_visible() const;
    bool quit_requested() const;
    void resume_workbench();

    void home();
    void configure();
    void stop();

    bool key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);

    std::string render(std::size_t columns, std::size_t rows);
    std::string render_navigation(std::size_t columns);

private:
    enum class Page { Home, Settings, Workbench, Capture, Help };
    enum SettingsCategory { Connection, Capture, Appearance, Logging, Advanced };
    enum Mode { AgentIntercept, Relay, OfflineIntercept };
    enum Payload { FullPayload, MetadataOnly };
    enum Direction { BothDirections, ClientToServer, ServerToClient };

    static constexpr std::size_t MAXIMUM_INPUT_CHARACTERS = 4096;

    static bool active_settings_match(const ProxySettings& left, const ProxySettings& right);

    bool input_event(const ftxui::Component& component, std::string& contents, TuiTextInput& state, ftxui::Event event);
    bool inputs_ready(bool appearance = false);

    void build_components();
    void build_navigation();
    void build_home();
    void build_settings();
    ftxui::Component navigation_button(std::string label, Page destination);
    ftxui::Component input(std::string& value, std::string placeholder, SettingsCategory category = Connection);

    std::string server_endpoint() const;
    std::string join_address() const;
    ftxui::Element navigation_view();
    ftxui::Element home_view();
    ftxui::Element help_view();
    ftxui::Element settings_view();
    ftxui::Element screen_view();

    void select_page(Page destination);
    void show_scripts();
    bool workbench_available() const;

    void start();
    void save();
    bool validate_settings();
    std::string settings_status() const;
    void update_choices();
    void load_choices();
    void settings_edited();
    void discard_settings();
    void reset_category();

    void load_preferences();
    void load_pane();
    bool store_pane();
    std::vector<ftxui::Component> category_controls() const;
    std::string preferences_status() const;
    bool preferences_edited() const;
    bool category_pending(int selected) const;
    bool can_discard() const;

    void move_focus(bool reverse);
    void mouse_event(std::string_view sequence);

    ProxyConnectionAccess access;
    ProxySettings settings;
    ProxySettings initial_settings;
    TuiPreferencesAccess preferences_access;
    std::function<void()> open_scripts;
    TuiPreferences preferences;
    TuiPreferences opened_preferences;
    std::optional<TuiPreferences> saved_preferences;
    std::string preferences_error;
    std::string pane_width;
    std::string pane_height;
    std::string pane_title;
    int pane_index = 0;
    int editing_pane = 0;
    bool pane_open = false;
    int category = Connection;
    int log_mode = 0;
    int language_index = 0;
    std::vector<std::string> languages;
    std::vector<std::string> categories{
        community_messages().text("tui.connection.connection"),
        community_messages().text("tui.connection.capture"),
        community_messages().text("tui.connection.appearance"),
        community_messages().text("tui.connection.logging"),
        community_messages().text("tui.connection.advanced")
    };
    std::vector<std::string> log_modes{community_messages().text("tui.connection.all_packets"), community_messages().text("tui.connection.important_packets"), community_messages().text("tui.connection.no_packet_logs")};
    std::vector<std::string> pane_labels;
    std::vector<TuiPaneView> pane_views;
    ProxyConnectionSnapshot current;

    std::optional<SessionSnapshot> session;
    std::size_t connections = 0;
    std::optional<ProxySettings> saved_settings;
    std::optional<ProxySettings> applied_settings;
    std::optional<ProxySettings> checked_settings;
    std::string validation_error;
    std::string notice;
    bool notice_error = false;
    bool open_when_ready = false;
    Page page = Page::Home;
    int mode = AgentIntercept;
    int payload = FullPayload;
    int direction = BothDirections;
    std::vector<std::string> modes{community_messages().text("tui.connection.inspect_java_agent"), community_messages().text("tui.connection.forward_only_no_agent"), community_messages().text("tui.connection.inspect_offline_server")};
    std::vector<std::string> payloads{community_messages().text("tui.connection.full_bytes"), community_messages().text("tui.connection.metadata_only")};
    std::vector<std::string> directions{community_messages().text("tui.connection.both"), community_messages().text("tui.connection.to_server"), community_messages().text("tui.connection.to_client")};
    std::vector<ftxui::Component> inputs;
    std::vector<SettingsCategory> input_categories;
    std::vector<std::shared_ptr<TuiTextInput>> input_states;
    ftxui::Component navigation;
    ftxui::Component home_controls;
    ftxui::Component setup_controls;
    std::vector<ftxui::Component> setup_buttons;
    ftxui::Component settings_controls;
    ftxui::Component home_button;
    ftxui::Component navigation_settings_button;
    ftxui::Component navigation_stop_button;
    ftxui::Component workbench_button;
    ftxui::Component start_button;
    ftxui::Component stop_button;
    ftxui::Component settings_button;
    ftxui::Component capture_button;
    ftxui::Component help_button;
    ftxui::Component quit_button;
    ftxui::Component home_workbench_button;
    ftxui::Component scripts_button;
    ftxui::Component settings_actions;
    ftxui::Component validate_button;
    ftxui::Component save_button;
    ftxui::Component server_input;
    ftxui::Component server_port_input;
    ftxui::Component listen_input;
    ftxui::Component listen_port_input;
    ftxui::Component mode_input;
    ftxui::Component agent_input;
    ftxui::Component capture_input;
    ftxui::Component capture_path_input;
    ftxui::Component payload_input;
    ftxui::Component direction_input;
    ftxui::Component packets_input;
    ftxui::Component limit_input;
    ftxui::Component category_menu;
    ftxui::Component colors_input;
    ftxui::Component pane_input;
    ftxui::Component pane_selector;
    ftxui::Component pane_list;
    ftxui::Box pane_list_area;
    ftxui::Component width_input;
    ftxui::Component height_input;
    ftxui::Component log_input;
    ftxui::Component language_input;
    ftxui::Component discard_button;
    ftxui::Component reset_button;
    ftxui::Component root;
    std::optional<int> settings_scroll;
    ftxui::Element settings_document;
    ftxui::Box settings_viewport_area;
    bool quit = false;
    std::size_t mouse_columns = 0;
    std::size_t mouse_rows = 0;
    std::unique_ptr<TuiCaptureFiles> captures;
};

}
