// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspace.hpp"

#include <array>
#include <ostream>

namespace m1tmc::test::navigation {

using m1tmc::test::contains_line;
using m1tmc::test::mouse_at;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;

using m1tmc::DraftAction;
using m1tmc::DraftCommand;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::DraftWorkspaceSnapshot;
using m1tmc::InterceptionAction;
using m1tmc::InterceptionCommand;
using m1tmc::InterceptionSnapshot;
using m1tmc::InterceptionWorkspaceAccess;
using m1tmc::PacketDirection;
using m1tmc::PacketDraftStore;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryEntry;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::ScriptWorkspaceAccess;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalLog;
using m1tmc::TuiWorkspace;
using std::array;
using std::byte;
using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

constexpr array<string_view, 9> keys{
    "\x1bOP",
    "\x1bOQ",
    "\x1bOR",
    "\x1b[17~",
    "\x1bOS",
    "\x1b[15~",
    "\x1b[20~",
    "\x1b[19~",
    "\x1b[18~"
};
constexpr array<string_view, 9> labels{
    "F1 Packets",
    "F2 Repeater",
    "F3 Intercept",
    "F6 Scripts",
    "F4 Entities",
    "F5 Server",
    "F9 Logs",
    "F8 Status",
    "F7 Runs"
};

inline PlayPacketEvent packet(uint64_t sequence, unsigned char slot) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
    event.original.identifier = 0x34;
    event.original.payload = {byte{0}, static_cast<byte>(slot)};

    return event;
}

struct WorkspaceFixture {
    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Login, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, false, false},
        {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}
    };
    PacketHistory history;
    PacketDraftStore drafts;
    TerminalLog log;
    InterceptionSnapshot intercept;
    vector<m1tmc::ConnectionStatusLine> status_lines{{"Capture: off"}, {"Output controls: \x1b[2J"}};
    uint64_t last_send_session = 0;

    unsigned sends = 0;
    unsigned interception_commands = 0;
    unsigned script_runs = 0;

    WorkspaceFixture() {
        history.record(packet(1, 0));
        intercept.ready = true;
        intercept.maximum_frames = 4096;
        intercept.maximum_bytes = 1024 * 1024;
        intercept.remaining_ms = 10000;
        std::ostream output(&log);
        output << "Log controls: \x1b[31m\n";
    }

    DraftWorkspaceAccess draft_access() {
        DraftWorkspaceAccess result;
        result.snapshot = [this](uint64_t) {
            return DraftWorkspaceSnapshot{drafts.snapshot(), {}};
        };
        result.create = [this](uint64_t, const PacketHistoryEntry& entry) {
            return drafts.create(entry);
        };
        result.change = [this](uint64_t, const DraftCommand& command) -> expected<void, string> {
            switch (command.action) {
                case DraftAction::Edit:
                    return drafts.edit(command.id, command.payload);
                case DraftAction::EditField:
                    return drafts.edit_field(command.id, command.expression);
                case DraftAction::Reset:
                    return drafts.reset(command.id);
                case DraftAction::Delete:
                    if (!drafts.erase(command.id)) {
                        return unexpected("Missing draft.");
                    }

                    return {};
            }

            return unexpected("Unexpected draft action.");
        };
        result.send = [this](uint64_t number, uint64_t) -> expected<uint64_t, string> {
            ++sends;
            last_send_session = number;

            return 100;
        };
        return result;
    }

    InterceptionWorkspaceAccess interception_access() {
        InterceptionWorkspaceAccess result;
        result.snapshot = [this](auto) { return intercept; };
        result.command = [this](auto, const InterceptionCommand& command) {
            ++interception_commands;

            if (command.action == InterceptionAction::Arm) {
                intercept.armed = true;
                intercept.direction = command.direction;
                intercept.identifier = command.identifier;
                intercept.policy = command.policy;
            } else if (
                command.action == InterceptionAction::Forward ||
                command.action == InterceptionAction::Drop ||
                command.action == InterceptionAction::Disable
            ) {
                intercept.held.reset();
                intercept.armed = false;
            }

            return string("Applied interception action.");
        };

        return result;
    }

    TuiWorkspace workspace(std::filesystem::path directory = {}) {
        ScriptWorkspaceAccess scripts;
        scripts.directory = std::move(directory);
        scripts.run = [this](auto, auto, const auto&) {
            ++script_runs;

            return string("Started.");
        };
        return TuiWorkspace([this] { return sessions; }, [this](auto, const auto& filter) { return history.snapshot(filter); }, draft_access(),
                            [this] { return status_lines; }, interception_access(), scripts, log);
    }
};

struct FileDirectory {
    std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("m1tmc-mouse-files-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    FileDirectory() {
        std::filesystem::create_directories(root / "scripts");
        std::filesystem::create_directory(root / "campaigns");
    }

    ~FileDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

inline void assert_layout(const vector<string>& screen, size_t rows, size_t columns) {
    require(screen.size() == rows, "The composed screen must fit the terminal height.");

    for (const auto& line : screen) {
        require(screen_width(line) < columns && line.find('\x1b') == string::npos, "All data and key hints must fit without terminal control injection.");
    }
    for (const auto label : labels) {
        require(contains_line(screen, label), "Every workspace key must stay visible at minimum size.");
    }
}

inline void click(TuiWorkspace& ui, const string& frame, string_view label, size_t occurrence = 0) {
    const auto pressed = mouse_at(frame, label, 0, occurrence);
    auto released = pressed;
    released.back() = 'm';
    ui.mouse(pressed);
    ui.mouse(released);
}

struct PaneDivider {
    int x;
    int y;
    bool stacked;
};

inline PaneDivider pane_divider(const string& frame) {
    const auto lines = screen_lines(frame);
    bool primary = false;

    for (size_t row = 0; row < lines.size(); ++row) {
        if (lines[row].contains("╭")) {
            primary = true;

            if (lines[row].contains("╮╭")) {
                const auto end = lines[row].find("╮");

                return {static_cast<int>(screen_width(lines[row].substr(0, end))), static_cast<int>(row + 1), false};
            }
        }
        if (primary && lines[row].contains("╰")) {
            return {10, static_cast<int>(row), true};
        }
    }

    throw std::runtime_error("Could not locate a pane divider: " + frame);
}

inline string pointer(int flags, int x, int y, bool released = false) {
    return "\x1b[<" + std::to_string(flags) + ';' + std::to_string(x + 1) + ';' + std::to_string(y + 1) + (released ? 'm' : 'M');
}

inline void drag_divider(TuiWorkspace& ui, const PaneDivider& divider, int distance, bool release = true) {
    ui.mouse(pointer(0, divider.x, divider.y));
    ui.mouse(pointer(32, divider.x + (divider.stacked ? 0 : distance), divider.y + (divider.stacked ? distance : 0)));

    if (release) {
        ui.mouse(pointer(0, divider.x + (divider.stacked ? 0 : distance), divider.y + (divider.stacked ? distance : 0), true));
    }
}

void test_repeater_grid_paste();
void test_grid_restore_after_rejected_paste();
void test_shared_workspace_interactions();
void test_packet_context_transfers();
void test_field_actions_override_toolbar_focus();
void test_navigation_and_help();
void test_help_and_shell_suspension();
void test_packet_navigation_preserves_csi_and_ss3_key_sequences();
void test_remaining_workspace_layouts();
void test_mouse_navigation_and_actions();
void test_packet_filter_controls_and_pins();
void test_packet_subsections();
void test_packet_catalog_workflow();
void test_pane_dragging_and_preferences();
void test_byte_divider_preferences();
void test_packet_and_repeater_responsive_layout();
void test_file_mouse_opening();
void test_scrolled_file_mouse_opening();
void test_campaign_file_mouse_opening();
void test_packet_experiment_journey();
void test_nested_byte_navigation();
void test_operational_navigation();
void test_small_terminal_and_row_selection();
void test_packet_list_viewport();
void test_pane_scrolling_and_boundaries();
void test_entity_row_selection();
void test_packet_byte_mouse_navigation();
void test_repeater_and_intercept_direct_controls();
void test_interception_browser_mouse_selection();
void test_held_field_mouse_selection();
void test_held_packet_action_strip();
void test_interception_toolbar_focus();
void test_document_mouse_caret();
void test_script_mouse_caret();
void test_filter_cancellation();
void test_editor_and_send_cancellation();
void test_interception_cancellation();
void test_script_buffer_and_resize();
void test_listener_reset_preserves_local_work();
void test_listener_reset_cancels_packet_actions();

}
