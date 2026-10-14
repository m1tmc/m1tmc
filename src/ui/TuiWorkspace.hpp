#pragma once

#include "ui/TerminalLog.hpp"
#include "ui/TuiModel.hpp"
#include "ui/TuiRepeater.hpp"
#include "ui/TuiInterception.hpp"
#include "ui/TuiScripts.hpp"
#include "ui/TuiEntities.hpp"
#include "ui/TuiFingerprint.hpp"
#include "ui/TuiMutations.hpp"
#include "ui/TuiCampaigns.hpp"

namespace m1tmc {

class TuiWorkspace {
public:
    using SessionReader = std::function<std::vector<SessionSnapshot>()>;
    using StatusReader = std::function<std::vector<std::string>()>;
    TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs);
    TuiWorkspace(const TuiWorkspace&) = delete;
    TuiWorkspace& operator=(const TuiWorkspace&) = delete;
    void set_entities(EntityWorkspaceAccess access);
    void set_fingerprint(FingerprintWorkspaceAccess access);
    void set_mutations(MutationWorkspaceAccess access, std::filesystem::path script_directory);
    void refresh();
    bool key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    void mouse(std::string_view sequence, std::size_t top_rows = 0);
    void back();
    void navigate(int offset);
    std::string render(std::size_t columns, std::size_t rows);

private:
    enum class Page {
        Packets,
        Repeater,
        Intercept,
        Scripts,
        Entities,
        Server,
        Logs,
        Status,
        Campaigns
    };
    bool input_active() const;
    void select_page(Page next);
    void create_draft();
    void open_inspector();
    void begin_filter(unsigned char kind);
    void edit_filter(unsigned char value);
    void edit_active_input(unsigned char value);
    bool handle_navigation_key(unsigned char value);
    void handle_page_key(unsigned char value);
    std::vector<std::string> help_lines() const;
    TuiPage render_info(std::size_t rows, std::size_t columns);
    TuiPage active_view(std::size_t rows, std::size_t columns);
    void build_controls();
    void update_actions();
    ftxui::Element screen_view();
    ftxui::Element button_rows(const std::vector<ftxui::Component>& buttons, const std::vector<std::string>& labels) const;
    std::size_t button_row_count(const std::vector<std::string>& labels) const;
    SessionReader sessions;
    HistorySnapshotReader history;
    DraftWorkspaceAccess drafts;
    StatusReader status;
    TerminalLog& logs;
    TuiModel model;
    TuiRepeater repeater;
    TuiInterception intercept;
    TuiScripts scripts;
    TuiEntities entities;
    TuiFingerprint fingerprint;
    TuiMutations mutations;
    TuiCampaigns campaigns;
    TuiByteInspector inspector;
    TerminalLogView log_view;
    Page page = Page::Packets;
    bool help = false;
    std::size_t info_offset = 0;
    unsigned char filter_kind = 0;
    std::string filter_text;
    std::string notice;
    TuiPage displayed;
    std::vector<TuiAction> displayed_actions;
    std::vector<std::string> action_labels;
    std::vector<std::string> navigation_labels;
    std::vector<ftxui::Component> navigation_buttons;
    std::vector<ftxui::Component> action_buttons;
    ftxui::Component navigation_controls;
    ftxui::Component action_controls;
    ftxui::Component root;
    std::size_t render_columns = 0;
    std::size_t render_rows = 0;
    bool view_dirty = true;
    bool drawable = false;
};

}
