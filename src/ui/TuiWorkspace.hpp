// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/TuiModel.hpp"
#include "control/ProxyConnection.hpp"
#include "ui/TuiPreferences.hpp"
#include "ui/components/TuiTextInput.hpp"
#include "ui/terminal/TerminalLogView.hpp"
#include "ui/workspaces/TuiTestResults.hpp"
#include "ui/workspaces/TuiEntities.hpp"
#include "ui/workspaces/TuiFingerprint.hpp"
#include "ui/workspaces/TuiInterception.hpp"
#include "ui/workspaces/TuiPacketTesting.hpp"
#include "ui/workspaces/TuiPacketCatalog.hpp"
#include "ui/workspaces/TuiRepeater.hpp"
#include "ui/workspaces/TuiScripts.hpp"

#include <ftxui/screen/screen.hpp>

#include <chrono>
#include <optional>

namespace m1tmc {

class TuiWorkspace {
public:
    using SessionReader = std::function<std::vector<SessionSnapshot>()>;
    using StatusReader = std::function<std::vector<ConnectionStatusLine>()>;

    TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs);
    TuiWorkspace(const TuiWorkspace&) = delete;
    TuiWorkspace& operator=(const TuiWorkspace&) = delete;

    void set_entities(EntityWorkspaceAccess access);
    void set_fingerprint(FingerprintWorkspaceAccess access);
    void set_packet_testing(PacketVariationWorkspaceAccess access, std::filesystem::path script_directory);
    void set_preferences_file(std::filesystem::path file);
    TuiPreferencesAccess preferences_access();
    void cancel_drag();
    void open_scripts();
    void suspend();
    void reset_connection();
    void refresh();
    std::optional<std::uint64_t> selected_session() const;
    bool editing_script() const;
    bool can_quit();
    bool key(unsigned char value);
    void paste(unsigned char value);
    void finish_paste();
    void escape(std::string_view sequence);
    void mouse(std::string_view sequence, std::size_t top_rows = 0);
    void back();
    void navigate(int offset);
    std::string render(std::size_t columns, std::size_t rows, std::size_t top_rows = 0);
    std::optional<TuiTextCursor> caret() const;

private:
    enum class Page {
        Packets,
        Repeater,
        Intercept,
        Entities,
        Server,
        Scripts,
        TestResults,
        Status,
        Logs
    };

    struct FileClick {
        std::chrono::steady_clock::time_point time;
        std::string filename;
        std::size_t row;
        int x;
        int y;
        bool released = false;
    };

    struct PaneDrag {
        std::string view;
        std::optional<TuiPaneSize> original;
        ftxui::Box primary;
        ftxui::Box secondary;
        bool stacked;
        int start;
        int grab_offset;
        bool changed = false;
    };

    struct ContextBinding {
        Page page;
        std::optional<std::uint64_t> session;
        std::optional<SessionSnapshot> connection;
        std::string title;
        std::string row;
        std::optional<std::size_t> selected;
        std::optional<PacketHistoryEntry> packet;
    };

    std::vector<TuiAction> context_actions(const TuiPage& view) const;
    ContextBinding context_binding(const TuiPage& view) const;
    bool context_matches(const TuiPage& view) const;
    void open_context_menu(int x, int y);
    void activate_context_action(unsigned char value);
    void copy_packet_details();
    std::string layout_key(bool byte_view) const;
    bool packet_colors_enabled() const;
    void apply_preferences(TuiPage& result, std::size_t columns, std::size_t rows) const;
    void save_preferences();
    std::expected<void, std::string> persist_preferences(const TuiPreferences& updated);
    bool drag_mouse(const ftxui::Mouse& mouse);
    void update_drag(const ftxui::Mouse& mouse);
    bool input_active() const;
    bool byte_inspector_visible() const;
    void select_page(Page next);
    void create_draft();
    void refresh_repeater();
    void create_catalog_draft(bool from_template);
    void open_inspector();
    void close_inspector();
    void begin_filter(unsigned char kind);
    void edit_filter(unsigned char value);
    void edit_active_input(unsigned char value);
    bool handle_navigation_key(unsigned char value);
    void handle_page_key(unsigned char value);
    std::vector<std::string> help_lines() const;
    std::vector<std::string> help_reference(bool workflow_only = false) const;
    void show_help(bool visible);
    TuiPage render_info(std::size_t rows, std::size_t columns);
    TuiPage active_view(std::size_t rows, std::size_t columns);
    void build_controls();
    void scroll_details(int amount);
    void scroll_details_to(std::size_t offset);
    void click_row(const ftxui::Mouse& mouse, std::size_t row);
    ftxui::Element screen_view();
    void pause_following();
    std::string list_context(bool secondary = false) const;

    TuiTextInput text_input;
    TuiContextMenu context_menu;
    std::optional<ContextBinding> menu_binding;
    std::string clipboard_request;

    SessionReader sessions;
    HistorySnapshotReader history;
    DraftWorkspaceAccess drafts;
    StatusReader status;
    TerminalLog& logs;

    TuiModel model;
    TuiPacketCatalog catalog;
    TuiRepeater repeater;
    TuiInterception intercept;
    TuiScripts scripts;
    TuiEntities entities;
    TuiFingerprint fingerprint;
    TuiPacketTesting packet_testing;
    TuiTestResults test_results;
    TuiByteInspector inspector;
    TerminalLogView log_view;

    Page page = Page::Packets;
    bool help = false;
    int help_section = 0;
    std::size_t previous_info_offset = 0;
    bool layout_controls = false;
    TuiPreferences preferences;
    std::optional<TuiPreferences> saved_preferences;
    std::string preferences_error;
    std::filesystem::path preferences_file;
    std::optional<PaneDrag> pane_drag;
    std::size_t info_offset = 0;
    bool status_diagnostics = false;
    unsigned char filter_kind = 0;
    std::string filter_text;
    std::string notice;

    TuiListViewports list_viewports;
    TuiPage displayed;
    TuiPageAreas areas;
    std::optional<FileClick> file_click;
    TuiActionBar action_bar;
    TuiActionBar section_bar;
    std::vector<std::string> navigation_labels;
    std::vector<ftxui::Component> navigation_buttons;
    ftxui::Component navigation_controls;
    ftxui::Component root;
    std::size_t render_columns = 0;
    std::size_t render_rows = 0;
    bool view_dirty = true;
    bool drawable = false;
    std::optional<ftxui::Screen> screen;
    std::string rendered_frame;
    bool toolbar_focused = false;
};

}
