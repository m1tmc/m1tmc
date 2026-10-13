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
    void set_entities(EntityWorkspaceAccess access);
    void set_fingerprint(FingerprintWorkspaceAccess access);
    void set_mutations(MutationWorkspaceAccess access, std::filesystem::path script_directory);
    void refresh();
    bool key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    void back();
    void navigate(int offset);
    std::vector<std::string> render(std::size_t columns, std::size_t rows);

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
    std::vector<std::string> render_info(std::vector<std::string> screen, std::size_t columns);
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
};

}
