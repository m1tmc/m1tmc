// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ProxyConnection.hpp"
#include "control/SessionSnapshot.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>

#include <cstddef>
#include <memory>
#include <vector>

namespace m1tmc {

class TuiCaptureFiles;

class TuiConnection {
public:
    static constexpr std::size_t NAVIGATION_ROWS = 2;

    explicit TuiConnection(ProxyConnectionAccess access);
    ~TuiConnection();
    void refresh(std::optional<SessionSnapshot> session = {}, std::size_t connections = 0);
    bool workspace_visible() const;
    bool quit_requested() const;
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
    enum Mode { AgentIntercept, Relay, OfflineIntercept };
    enum Payload { FullPayload, MetadataOnly };
    enum Direction { BothDirections, ClientToServer, ServerToClient };

    bool input_event(const ftxui::Component& component, std::string& contents, TuiTextInput& state, ftxui::Event event);
    bool inputs_ready();
    void build_components();
    void build_navigation();
    void build_home();
    void build_settings();
    ftxui::Component navigation_button(std::string label, Page destination);
    ftxui::Component input(std::string& value, std::string placeholder);
    std::string server_endpoint() const;
    ftxui::Element navigation_view();
    ftxui::Element home_view();
    ftxui::Element help_view();
    ftxui::Element settings_view();
    ftxui::Element screen_view();
    void select_page(Page destination);
    bool workbench_available() const;
    void start();
    void save();
    bool validate_settings();
    std::string settings_status() const;
    void update_choices();
    void move_focus(bool reverse);
    void mouse_event(std::string_view sequence);

    ProxyConnectionAccess access;
    ProxySettings settings;
    ProxyConnectionSnapshot current;
    std::optional<SessionSnapshot> session;
    std::size_t connections = 0;
    std::optional<ProxySettings> saved_settings;
    std::optional<ProxySettings> applied_settings;
    std::optional<ProxySettings> checked_settings;
    std::string validation_error;
    std::string notice;
    bool notice_error = false;
    bool advanced = false;
    bool open_when_ready = false;
    Page page = Page::Home;
    int mode = AgentIntercept;
    int payload = FullPayload;
    int direction = BothDirections;
    std::vector<std::string> modes{"Inspect (Java agent)", "Forward only (no agent)", "Inspect (offline server)"};
    std::vector<std::string> payloads{"Full bytes", "Metadata only"};
    std::vector<std::string> directions{"Both", "To server", "To client"};
    std::vector<ftxui::Component> inputs;
    std::vector<std::shared_ptr<TuiTextInput>> input_states;
    ftxui::Component navigation;
    ftxui::Component home_controls;
    ftxui::Component setup_controls;
    std::vector<ftxui::Component> setup_buttons;
    ftxui::Component settings_controls;
    ftxui::Component home_button;
    ftxui::Component navigation_settings_button;
    ftxui::Component workbench_button;
    ftxui::Component start_button;
    ftxui::Component stop_button;
    ftxui::Component settings_button;
    ftxui::Component capture_button;
    ftxui::Component help_button;
    ftxui::Component quit_button;
    ftxui::Component home_workbench_button;
    ftxui::Component settings_actions;
    ftxui::Component validate_button;
    ftxui::Component apply_button;
    ftxui::Component save_button;
    ftxui::Component back_button;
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
    ftxui::Component advanced_input;
    ftxui::Component root;
    bool quit = false;
    std::size_t mouse_columns = 0;
    std::size_t mouse_rows = 0;
    std::unique_ptr<TuiCaptureFiles> captures;
};

}
