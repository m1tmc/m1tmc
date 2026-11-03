// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/TuiWorkspace.hpp"

#include <boost/asio/io_context.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::mouse_at;
using m1tmc::test::render_test_page;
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

constexpr array<string_view, 9> keys{"\x1bOP", "\x1bOQ", "\x1bOR", "\x1b[17~", "\x1bOS", "\x1b[15~", "\x1b[20~", "\x1b[19~", "\x1b[18~"};
constexpr array<string_view, 9> labels{
    "F1 Packets", "F2 Repeater", "F3 Intercept", "F6 Scripts", "F4 Entities", "F5 Server", "F9 Logs", "F8 Status", "F7 Runs"};

bool contains(const vector<string>& screen, string_view text) {
    return std::ranges::any_of(screen, [text](const auto& line) { return line.contains(text); });
}

void type(TuiWorkspace& ui, string_view text) {
    for (const unsigned char value : text) {
        ui.key(value);
    }
}

PlayPacketEvent packet(uint64_t sequence, unsigned char slot) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
    event.original.identifier = 0x34;
    event.original.payload = {byte{0}, static_cast<byte>(slot)};
    return event;
}

struct Fixture {
    vector<SessionSnapshot> sessions{{1, ProtocolState::Login, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, false, false},
        {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    PacketHistory history;
    PacketDraftStore drafts;
    TerminalLog log;
    InterceptionSnapshot intercept;
    vector<string> status_lines{"Capture: off", "Output controls: \x1b[2J"};
    uint64_t last_send_session = 0;
    unsigned sends = 0;
    unsigned interception_commands = 0;
    unsigned script_runs = 0;

    Fixture() {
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
        return {[this](auto) { return intercept; },
            [this](auto, const InterceptionCommand& command) {
                ++interception_commands;
                if (command.action == InterceptionAction::Arm) {
                    intercept.armed = true;
                    intercept.direction = command.direction;
                    intercept.identifier = command.identifier;
                    intercept.policy = command.policy;
                } else if (command.action == InterceptionAction::Forward || command.action == InterceptionAction::Drop ||
                    command.action == InterceptionAction::Disable) {
                    intercept.held.reset();
                    intercept.armed = false;
                }
                return string("Applied interception action.");
            }};
    }

    TuiWorkspace workspace(std::filesystem::path directory = {}) {
        ScriptWorkspaceAccess scripts;
        scripts.directory = std::move(directory);
        scripts.run = [this](auto, auto) {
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

void assert_layout(const vector<string>& screen, size_t rows, size_t columns) {
    require(screen.size() == rows, "The composed screen must fit the terminal height.");

    for (const auto& line : screen) {
        require(screen_width(line) < columns && line.find('\x1b') == string::npos, "All data and key hints must fit without terminal control injection.");
    }
    for (const auto label : labels) {
        require(contains(screen, label), "Every workspace key must stay visible at minimum size.");
    }
}

void test_help_and_shell_suspension() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.render(120, 30);
    const auto selected = ui.selected_session();
    ui.key('?');
    auto frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Essentials") && contains(screen_lines(frame), "3 Reference"),
        "Help must begin with a compact overview and visible access to advanced reference.");
    ui.escape("\x1b[Z");
    ui.key('\r');
    require(!contains(screen_lines(ui.render(120, 30)), "Help | current workspace"),
        "Help actions must support the same keyboard focus and activation as workspace actions.");
    ui.key('?');
    ui.render(120, 30);
    ui.key('\t');
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "[2 Workflow]") && ui.selected_session() == selected,
        "Tab in Help must navigate help sections without changing the selected Minecraft session.");
    require(!ui.key('q') && !contains(screen_lines(ui.render(120, 30)), "Help | current workspace"),
        "Quit within Help must dismiss Help and preserve the workspace.");
    ui.escape("\x1b[21;2~");
    require(contains(screen_lines(ui.render(120, 30)), "Send to Repeater"), "The fixture must expose packet Actions.");
    ui.suspend();
    require(!contains(screen_lines(ui.render(120, 30)), "Send to Repeater") && ui.selected_session() == selected,
        "Leaving Workbench for Home or Settings must discard transient menus and retain session selection.");
    ui.escape("\x1b[21;2~");
    ui.render(120, 30);
    require(!contains(screen_lines(ui.render(80, 24)), "Send to Repeater"), "Resizing must dismiss old menu geometry and click targets.");
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Help and shell transitions must not execute live operations.");
}

void test_navigation_and_help() {
    Fixture fixture;
    auto ui = fixture.workspace();
    const auto navigation = screen_lines(ui.render(160, 30)).front();
    size_t previous = 0;
    for (const auto label : {"F1 Packets", "F2 Repeater", "F3 Intercept", "F4 Entities", "F5 Server", "F6 Scripts", "F7 Runs", "F8 Status", "F9 Logs"}) {
        const auto position = navigation.find(label);
        require(position != string::npos && position >= previous, "Workbench tabs must follow the packet, observation, automation and diagnostic workflow.");
        previous = position + string_view(label).size();
    }
    ui.refresh();
    for (size_t index = 0; index < keys.size(); ++index) {
        ui.escape(keys[index]);
        ui.refresh();
        const auto screen = screen_lines(ui.render(80, 24));
        assert_layout(screen, 24, 80);

        require(contains(screen, '[' + string(labels[index]) + ']'), "A workspace switch must show exactly the selected page.");

        ui.key('?');
        auto help = screen_lines(ui.render(80, 24));

        require(contains(help, "Help | current workspace"), "Help must be available in every workspace.");

        if (index == 1) {
            require(contains(help, "s then Enter"), "Repeater help must explain explicit sending.");
        }
        if (index == 5) {
            require(contains(help, "No probes are sent"), "Server help must state its passive behavior.");
        }
        if (index == 0) {
            ui.key('3');
            ui.navigate(1000);
            help = screen_lines(ui.render(80, 24));
            assert_layout(help, 24, 80);

            require(contains(help, "Ctrl+C or Ctrl+D exits") && contains(help, "F12 stops the proxy"),
                "Help must distinguish exiting from stopping the proxy.");
            require(contains(help, "q stops to Home") && contains(help, "q exits"), "Help must explain both workbench quit contexts.");
        }
        ui.key('?');

        require(!contains(screen_lines(ui.render(80, 24)), "Help | current workspace"), "Closing help must restore its source page.");

        ui.back();

        require(contains(screen_lines(ui.render(80, 24)), "[F1 Packets]"), "Esc must return each workspace to packets.");
    }

    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0, "Navigation and help must never perform network actions.");

    for (const auto sequence : {"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~"}) {
        ui.escape(sequence);
    }

    require(contains(screen_lines(ui.render(80, 24)), "[F4 Entities]"), "CSI forms of F1-F4 must also navigate.");

    ui.back();
    ui.key('b');
    ui.key('B');

    require(contains(screen_lines(ui.render(80, 24)), "Pinned packets |"), "The bookmark snapshot must remain accessible.");

    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "Packets |"), "Esc must leave bookmarks for the packet list.");

    ui.escape(keys[7]);
    ui.key('\t');

    require(
        contains(screen_lines(ui.render(80, 24)), "Connection 1 of 2"), "Tab on Status must update the selected connection without exposing its internal ID.");
    require(ui.key('q'), "q must quit outside an editor.");
}

void test_operational_navigation() {
    Fixture fixture;
    fixture.status_lines = {"Connection status: listening | 127.0.0.1:25566", "Capture: FAILED", "File: capture.jsonl",
        "Records: 10 | filtered events: 0", "Output events dropped: 3 | sink failures: 1"};
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[7]);
    auto frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Inspection: encrypted Play ready") && !contains(screen_lines(frame), "Packet retention and display"),
        "Status must separate usable encrypted inspection from optional retention diagnostics.");
    require(contains(screen_lines(frame), "Connection status: listening") && contains(screen_lines(frame), "Capture: FAILED") &&
            contains(screen_lines(frame), "Output events dropped: 3") && !contains(screen_lines(frame), "Records: 10"),
        "Operational failures must stay visible in the summary while detailed capture counters remain available through diagnostics.");

    ui.mouse(mouse_at(frame, "d Diagnostics", 0));
    require(contains(screen_lines(ui.render(120, 30)), "Technical details"), "The Status diagnostics action must reveal the existing detailed state.");
    ui.navigate(10);
    require(contains(screen_lines(ui.render(120, 30)), "Packet retention and display"), "Status details must keep retention information reachable by scrolling.");
    ui.key('d');
    fixture.sessions.back().inspecting = false;
    fixture.sessions.back().ready = false;
    ui.refresh();
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Encryption: enabled") && contains(screen_lines(frame), "Inspection: relay only") &&
            contains(screen_lines(frame), "Packet sending: unavailable"),
        "Encrypted relay traffic must not appear inspectable or injection-ready.");
    fixture.sessions.clear();
    fixture.status_lines = {"Connection status: stopped", "Proxy error: Address already in use.", "Capture: off"};
    ui.refresh();
    require(contains(screen_lines(ui.render(120, 30)), "Proxy error: Address already in use.") && contains(screen_lines(ui.render(120, 30)), "No active"), "Status must not retain the disconnected session's inspection readiness.");

    std::ostream output(&fixture.log);
    output << "[ERROR] Selected failure\n[INFO] Most recent line\n";
    ui.escape(keys[6]);
    frame = ui.render(120, 30);
    ui.mouse(mouse_at(frame, "[ERROR] Selected failure", 0));
    output << "[INFO] A later event\n";
    ui.refresh();
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "paused view") && !contains(screen_lines(frame), "A later event"),
        "Clicking an older log row must freeze inspection while logging continues.");
    ui.mouse(mouse_at(frame, "Space Resume live", 0));
    require(contains(screen_lines(ui.render(120, 30)), "A later event"), "The log action must restore live following.");
    output << string(480, 'x') << " DETAIL END" << '\n';
    ui.refresh();
    ui.render(80, 24);
    ui.key(']');
    ui.key(']');
    frame = ui.render(80, 24);
    require(contains(screen_lines(frame), "paused view") && contains(screen_lines(frame), "DETAIL END"),
        "Detail scrolling must expose the end of a long output line and freeze live inspection.");

    ui.key(' ');
    ui.key('2');
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "[ERROR] Selected failure") && !contains(screen_lines(frame), "[INFO] Most recent line"),
        "The Logs severity control must show operational issues without routine output.");
    ui.mouse(mouse_at(frame, "/ Filter", 0));
    for (const char character : string("SELECTED")) {
        ui.key(character);
    }
    ui.key('\r');
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Filter: SELECTED") && contains(screen_lines(frame), "[ERROR] Selected failure"),
        "Mouse-opened log search must filter case-insensitively without changing verbosity.");
    ui.escape("\x1b[21;2~");
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Copy message"), "Log inspection must expose copying through keyboard Actions.");
    ui.mouse(mouse_at(frame, "Copy message", 0));
    require(ui.render(120, 30).starts_with("\x1b]52;c;"), "Copying a log message must emit a bounded terminal clipboard request.");
    ui.key('x');
    ui.key('1');

    for (const auto columns : {80, 120, 160}) {
        assert_layout(screen_lines(ui.render(columns, 24)), 24, columns);
        ui.escape(keys[7]);
        assert_layout(screen_lines(ui.render(columns, 24)), 24, columns);
        ui.escape(keys[6]);
    }
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Operational navigation and diagnostics must never send packets or run scripts.");
}

void test_packet_navigation_preserves_csi_and_ss3_key_sequences() {
    Fixture fixture;
    for (uint64_t sequence = 2; sequence <= 24; ++sequence) {
        fixture.history.record(packet(sequence, static_cast<unsigned char>(sequence % 9)));
    }
    auto ui = fixture.workspace();
    ui.refresh();
    const auto selected = [&](uint64_t sequence) {
        return contains(screen_lines(ui.render(120, 40)), "#" + std::to_string(sequence) + " | c2s");
    };
    require(selected(24), "Live packet browsing must begin at the newest retained observation.");

    ui.escape("\x1b[B");
    require(selected(23), "CSI Down must advance by one retained packet.");
    ui.escape("\x1bOA");
    require(selected(24), "SS3 Up must return to the preceding retained packet.");
    ui.escape("\x1bOB");
    require(selected(23), "SS3 Down must use the same packet navigation as CSI Down.");
    ui.escape("\x1b[A");
    require(selected(24), "CSI Up must preserve the current packet occurrence identity.");
    ui.escape("\x1b[6~");
    require(selected(14), "Page Down must advance by the established ten-packet step.");
    ui.escape("\x1b[5~");
    require(selected(24), "Page Up must restore the original packet after one page down.");
    ui.escape("\x1b[C");
    require(selected(24), "An unrelated horizontal escape sequence must not move packet selection.");
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Navigating retained packets must not execute any forwarding, interception or script commands.");
}

void test_filter_cancellation() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('f');
    type(ui, "0xnope");
    ui.key('\r');

    require(contains(screen_lines(ui.render(80, 24)), "Invalid packet ID"), "Invalid filters must keep a correctable error visible.");

    ui.escape(keys[1]);

    require(contains(screen_lines(ui.render(80, 24)), "[F1 Packets]") && contains(screen_lines(ui.render(80, 24)), "Finish the edit"),
        "Workspace switches must not silently discard an active filter.");

    ui.key(21);
    type(ui, "0x34");
    ui.key('\r');
    ui.refresh();

    require(contains(screen_lines(ui.render(80, 24)), "ID 0x34"), "Corrected filter input must apply normally.");

    ui.key('/');
    for (const unsigned char value : string("q?\n")) {
        ui.paste(value);
    }
    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "held_item_slot") && fixture.sends == 0,
        "Cancelled paste must neither change the filter nor trigger shortcut actions.");

    ui.escape(keys[6]);

    require(contains(screen_lines(ui.render(80, 24)), "Log controls: ?[31m"), "Log controls must be displayed as text, not executed.");

    ui.back();
    ui.key('o');

    require(contains(screen_lines(ui.render(80, 24)), "received traffic"), "The current source filter must be visible.");
}

void test_editor_and_send_cancellation() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('n');

    require(fixture.drafts.snapshot().size() == 1 && contains(screen_lines(ui.render(80, 24)), "[F2 Repeater]"),
        "Creating a draft must open Repeater without sending.");

    ui.key('e');
    ui.key(21);
    type(ui, "0005");
    ui.escape(keys[0]);

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0}, "Switching during a hex edit must not apply it.");

    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "[F2 Repeater]"), "The first Esc must cancel editing and leave the draft visible.");

    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "Local drafts"), "The second Esc must return from bytes to the selected draft.");
    ui.back();
    require(contains(screen_lines(ui.render(80, 24)), "[F1 Packets]"), "Esc from drafts must return to packets.");

    ui.escape(keys[1]);
    ui.key('s');
    ui.escape(keys[0]);

    require(fixture.sends == 0 && contains(screen_lines(ui.render(80, 24)), "SEND draft 1"), "A function key must not confirm or discard a pending send.");

    ui.back();
    ui.key('\r');

    require(fixture.sends == 0, "Enter after cancelled confirmation must not send.");

    ui.key('u');
    ui.key('e');
    ui.key(21);
    type(ui, "0005");
    ui.back();

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0} && contains(screen_lines(ui.render(80, 24)), "Bytes |"),
        "Byte-editor cancellation must preserve the draft and inspector.");

    ui.back();
    ui.back();
    ui.escape(keys[1]);
    ui.key('J');

    require(contains(screen_lines(ui.render(80, 24)), "Document editor"), "Complete packet JSON must remain accessible.");
    require(!ui.key('q'), "q must be document text while editing, not a quit command.");

    ui.back();

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0}, "Cancelling a document must leave the draft untouched.");

    ui.key('s');
    ui.key('\r');

    require(fixture.sends == 1 && fixture.last_send_session == 2, "Only an explicit confirmation may send, in the selected session.");
}

void test_interception_cancellation() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[2]);
    ui.key('a');
    ui.back();

    require(fixture.interception_commands == 0, "Cancelling the rule prompt must not arm interception.");

    ui.key('a');
    ui.key('\r');

    require(fixture.interception_commands == 1 && fixture.intercept.armed, "An explicit rule confirmation must still arm.");

    fixture.intercept.held = m1tmc::PacketHistoryEntry{
        77, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
    ui.refresh();
    ui.key('f');
    ui.escape(keys[7]);

    require(fixture.interception_commands == 1 && contains(screen_lines(ui.render(80, 24)), "Enter: FORWARD"),
        "Switching while a release is pending must neither forward nor disable it.");

    ui.back();
    ui.key('\r');

    require(fixture.interception_commands == 1, "Cancelled held-packet confirmation must not release anything.");

    ui.back();
    ui.back();

    require(fixture.intercept.held && contains(screen_lines(ui.render(80, 24)), "HELD #77"),
        "Leaving Intercept must keep the hold and show its status on the packet screen.");

    fixture.intercept.held->sequence = 12345678901234567890ULL;
    ui.refresh();

    require(contains(screen_lines(ui.render(80, 24)), "HELD #12345678901234567890 | 10000 ms"),
        "The held sequence and timeout must remain visible on a narrow terminal.");

    ui.escape(keys[2]);
    ui.key('d');
    ui.key('\r');

    require(fixture.interception_commands == 2 && !fixture.intercept.held, "Explicit drop confirmation must still reach the backend.");
}

void test_script_buffer_and_resize() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[3]);
    ui.key('n');
    type(ui, "send c2s 0x34 0000\n");
    require(ui.editing_script(), "The terminal shell must recognize script editing before dispatching proxy shortcuts.");
    ui.escape(keys[0]);

    require(contains(screen_lines(ui.render(80, 24)), "[F6 Scripts]") && fixture.script_runs == 0,
        "A function key during script editing must not execute or discard the buffer.");

    ui.back();
    require(!ui.editing_script(), "Finishing editing must restore ordinary shell shortcut handling.");

    require(contains(screen_lines(ui.render(80, 24)), "*unsaved*"), "Esc from script editing must retain the unsaved buffer.");

    ui.back();
    ui.escape(keys[3]);

    require(contains(screen_lines(ui.render(80, 24)), "send c2s 0x34 0000"), "Reopening scripts must preserve edits from the previous visit.");

    ui.key('s');
    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "*unsaved*"), "Cancelling Save As must not drop the script text.");

    ui.key('r');

    require(fixture.script_runs == 0 && contains(screen_lines(ui.render(80, 24)), "Save the script"), "Unsaved buffers must not run.");

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 35U}, std::pair{200U, 70U}}) {
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
    }

    require(contains(screen_lines(ui.render(40, 10)), "80 columns"), "Small terminals must show a resize message.");

    ui.key('e');

    require(ui.key(4), "Ctrl+D must quit even while editing.");

    ui.back();
    fixture.sessions.clear();
    ui.refresh();
    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "No active connection"), "Session closure must release the displayed packet snapshot.");
}

void test_listener_reset_preserves_local_work() {
    FileDirectory directory;
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.refresh();
    ui.key('b');
    ui.key('w');
    ui.key('h');
    ui.escape(keys[3]);
    ui.key('n');
    type(ui, "protocol 772\nsend c2s 0x34 0005\n");
    ui.key(7);
    require(contains(screen_lines(ui.render(120, 30)), "Save and run as"), "The fixture must have a pending Save and run action.");

    ui.reset_connection();
    require(!ui.selected_session() && !ui.editing_script() && fixture.script_runs == 0 && fixture.sends == 0,
        "Listener reset must clear the connection and pending execution without sending or running anything.");
    ui.escape(keys[3]);
    auto frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "*unsaved*") && contains(screen_lines(frame), "send c2s 0x34 0005"),
        "Listener reset must retain the unsaved script buffer.");
    ui.key(m1tmc::TERMINAL_KEY_SAVE);
    type(ui, "retained");
    ui.key('\r');
    require(std::filesystem::exists(directory.root / "scripts" / "retained.m1t") && fixture.script_runs == 0,
        "Saving after a reset must not resume a cancelled Save and run action.");

    ui.escape(keys[0]);
    ui.refresh();
    require(ui.selected_session() == 2, "The later connection may reuse the old numeric session slot.");
    ui.key('2');
    require(contains(screen_lines(ui.render(120, 30)), "c2s 0x34"), "Hidden packet rules must survive listener reset.");
    ui.key('3');
    require(contains(screen_lines(ui.render(120, 30)), "Watched types | 1/32"), "Watched packet rules must survive listener reset.");
    ui.key('1');
    ui.key('B');
    require(contains(screen_lines(ui.render(120, 30)), "No matching pins."), "A reused numeric session must not inherit pinned packets from the old listener.");
    ui.reset_connection();
    ui.escape(keys[3]);
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "retained.m1t") && contains(screen_lines(frame), "send c2s 0x34 0005"),
        "Repeated listener cleanup must preserve the loaded script and its saved snapshot.");
}

void test_listener_reset_cancels_packet_actions() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('n');
    ui.key('s');
    require(contains(screen_lines(ui.render(120, 30)), "SEND draft 1"), "The fixture must have a pending packet send.");
    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[1]);
    ui.key('\r');
    require(fixture.sends == 0, "A draft with a reused ID must not inherit an old send confirmation.");
    ui.back();
    ui.key('e');
    ui.key(21);
    type(ui, "0005");
    require(contains(screen_lines(ui.render(120, 30)), "UNSAVED local bytes"), "The fixture must have an unapplied byte edit.");
    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[1]);
    require(fixture.drafts.find(1)->packet.payload.back() == byte{0} && fixture.sends == 0,
        "Listener cleanup must discard a pending byte edit without applying it to a reused draft.");
    fixture.intercept.held = fixture.history.find(1);
    ui.escape(keys[2]);
    ui.key('f');
    require(contains(screen_lines(ui.render(120, 30)), "Enter Confirm"), "The fixture must have a pending held-packet release.");
    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[2]);
    ui.key('\r');
    require(fixture.interception_commands == 0, "Listener cleanup must cancel pending interception actions.");
}

void click(TuiWorkspace& ui, const string& frame, string_view label, size_t occurrence = 0) {
    const auto pressed = mouse_at(frame, label, 0, occurrence);
    auto released = pressed;
    released.back() = 'm';
    ui.mouse(pressed);
    ui.mouse(released);
}

void test_nested_byte_navigation() {
    Fixture fixture;
    FileDirectory directory;
    m1tmc::MutationWorkspace variants;
    unsigned stops = 0;
    m1tmc::MutationWorkspaceAccess access;
    access.generate = [&](auto, auto id, const auto& recipe) { return variants.generate(fixture.drafts, id, recipe); };
    access.stop = [&](auto) {
        ++stops;
        return string("No active experiment.");
    };
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_mutations(access, directory.root / "scripts");
    ui.refresh();
    ui.key('n');
    ui.key('M');
    ui.escape("\x1b[B");
    ui.key('\r');
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type(ui, "0,1");
    ui.key('\r');
    ui.key('G');
    ui.key('j');
    const auto byte_pointer = [](const string& frame, size_t byte, int flags) {
        const auto lines = screen_lines(frame);
        for (size_t row = 0; row < lines.size(); ++row) {
            const auto offset = lines[row].find("00000000");
            if (offset != string::npos && lines[row].find('|', offset) != string::npos) {
                const auto column = screen_width(lines[row].substr(0, offset)) + 11 + byte * 4;
                return "\x1b[<" + std::to_string(flags) + ';' + std::to_string(column + 1) + ';' + std::to_string(row + 1) + 'M';
            }
        }
        throw std::runtime_error("Could not locate the inspector's byte grid.");
    };
    const auto inspect = [&](size_t columns) {
        ui.key('u');
        auto frame = ui.render(columns, 36);
        require(contains(screen_lines(frame), "Bytes | Read-only snapshot"), "The selected case must open its existing byte inspector.");
        ui.mouse(byte_pointer(frame, 1, 0));
        frame = ui.render(columns, 36);
        require(contains(screen_lines(frame), "Payload offset 1 | selected 1/1 bytes"),
            "Mouse selection in a nested inspector must select the clicked byte, using its actual column.");
        ui.mouse(byte_pointer(frame, 0, 4));
        frame = ui.render(columns, 36);
        require(contains(screen_lines(frame), "Payload offset 0 | selected 2/2 bytes"), "Nested inspectors must preserve Shift-click range selection.");
        ui.key('?');
        frame = ui.render(columns, 36);
        require(contains(screen_lines(frame), "Byte inspector") && !contains(screen_lines(frame), "g recipe"),
            "Help must describe the active byte inspector rather than its source workspace.");
        ui.back();
        require(contains(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must close Help before leaving its source inspector.");
        ui.key(m1tmc::TERMINAL_KEY_LAYOUT);
        require(contains(screen_lines(ui.render(columns, 36)), "r Reset pane sizes"), "Nested inspectors must expose shared layout controls.");
        ui.back();
        require(contains(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must close layout controls before the inspector.");
        ui.back();
        require(!contains(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must return to the inspector's source view.");
    };
    for (const size_t columns : {80, 120, 160}) {
        inspect(columns);
        require(contains(screen_lines(ui.render(columns, 36)), "Case 2 | slotId=1") && stops == 0,
            "Closing variant bytes must preserve the selected experiment without stopping execution.");
    }
    ui.back();
    require(contains(screen_lines(ui.render(120, 36)), "Repeater") && stops == 0,
        "Leaving a local preview must restore Repeater without stopping an unrelated or absent run.");

    m1tmc::PacketCampaignSnapshot saved;
    saved.run_id = 9;
    saved.session = 2;
    saved.batch_id = variants.snapshot()->id;
    saved.context = variants.snapshot()->source.context;
    saved.source_sequence = 1;
    saved.status = m1tmc::PacketCampaignStatus::Stopped;
    saved.options.last_case = 2;
    for (const auto& item : variants.snapshot()->cases) {
        saved.cases.push_back({item.index, m1tmc::PacketCampaignCaseStatus::Pending, {}, {}, item.packet});
    }
    require(m1tmc::save_packet_campaign_evidence(directory.root / "campaigns" / "bytes.json", saved).has_value(), "Saved byte-navigation fixture must persist.");
    ui.escape(keys[8]);
    ui.key('\r');
    ui.key('j');
    for (const size_t columns : {80, 120, 160}) {
        inspect(columns);
        require(contains(screen_lines(ui.render(columns, 36)), "Case 2 | Not attempted"), "Closing saved bytes must retain the selected historical result.");
    }
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0 && stops == 0,
        "Inspector navigation must never send, run scripts or stop its source experiment.");
}

void test_packet_experiment_journey() {
    Fixture fixture;
    FileDirectory directory;
    m1tmc::MutationWorkspace variants;
    boost::asio::io_context context;
    unsigned queued = 0;
    m1tmc::PacketCampaignRunner runner(context,
        [&](uint64_t session, const auto&, auto, uint64_t) -> expected<uint64_t, string> {
            require(session == 2, "Experiment writes must retain the source session.");
            return 700 + ++queued;
        },
        [&](uint64_t number) -> std::optional<SessionSnapshot> {
            const auto session = std::ranges::find(fixture.sessions, number, &SessionSnapshot::number);
            return session == fixture.sessions.end() ? std::nullopt : std::optional<SessionSnapshot>(*session);
        });
    m1tmc::MutationWorkspaceAccess access;
    access.generate = [&](auto, auto draft, const auto& recipe) { return variants.generate(fixture.drafts, draft, recipe); };
    access.run = [&](auto number, auto batch, const auto& options) {
        require(variants.snapshot() && variants.snapshot()->id == batch, "A run must use the reviewed variant batch.");
        return runner.start(number, *variants.snapshot(), options);
    };
    access.campaign = [&] { return runner.snapshot(); };
    access.stop = [&](auto) { return runner.stop(); };
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_mutations(access, directory.root / "scripts");
    ui.refresh();
    ui.key('n');
    auto frame = ui.render(120, 36);
    click(ui, frame, "M Packet experiments");
    frame = ui.render(120, 36);
    require(contains(screen_lines(frame), "Create variants") && !contains(screen_lines(frame), "Recipe:"),
        "Repeater must open a compact, structured variation form without requiring recipe syntax.");

    click(ui, frame, "Field          slotId");
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Edit");
    frame = ui.render(120, 36);
    click(ui, frame, "slotId =");
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Use field");
    frame = ui.render(120, 36);
    click(ui, frame, "Values         ");
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Edit");
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type(ui, "1,9,2");
    ui.key('\r');
    frame = ui.render(120, 36);
    click(ui, frame, "G Generate variants");
    frame = ui.render(120, 36);
    require(variants.snapshot() && variants.snapshot()->cases.size() == 3 && queued == 0 && contains(screen_lines(frame), "Invalid edit"),
        "Structured values must generate valid and invalid cases without transmitting.");
    require(!contains(screen_lines(frame), variants.snapshot()->id), "Batch hashes must not dominate the default case overview.");

    click(ui, frame, "s Test selection");
    ui.key('\r');
    require(contains(screen_lines(ui.render(120, 36)), "All generated cases"), "Test selection must offer all generated cases explicitly.");
    ui.key('\r');
    frame = ui.render(120, 36);
    click(ui, frame, "Last case      ");
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Change");
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type(ui, "2");
    ui.key('\r');
    for (const auto label : {"Delay          ", "Observe after  "}) {
        frame = ui.render(120, 36);
        click(ui, frame, label);
        frame = ui.render(120, 36);
        click(ui, frame, "Enter Change");
        ui.key(m1tmc::TERMINAL_KEY_CLEAR);
        type(ui, "0");
        ui.key('\r');
    }
    frame = ui.render(120, 36);
    click(ui, frame, "c Review run");
    require(queued == 0 && contains(screen_lines(ui.render(120, 36)), "Confirm experiment"), "Reviewing an experiment must not start it.");
    ui.key(m1tmc::TERMINAL_KEY_ESCAPE);
    require(queued == 0 && contains(screen_lines(ui.render(120, 36)), "Run experiment | settings"), "Cancelling confirmation must retain editable settings.");
    ui.key('c');
    ui.paste('\r');
    require(queued == 0, "Pasted Enter must never confirm experiment execution.");
    ui.key('\r');
    context.run_for(std::chrono::milliseconds(1));
    require(queued == 1, "Only explicit confirmation may queue a reviewed valid case.");
    PlayPacketEvent delivery;
    delivery.delivery = m1tmc::PlayPacketDelivery{701, true, {}};
    runner.observer()(2, delivery);
    context.restart();
    context.run_for(std::chrono::milliseconds(1));
    ui.refresh();
    frame = ui.render(120, 36);
    require(runner.snapshot().status == m1tmc::PacketCampaignStatus::Completed && queued == 1 &&
            contains(screen_lines(frame), "Selected: 2") && contains(screen_lines(frame), "skipped: 1") &&
            contains(screen_lines(frame), "not selected: 1") && contains(screen_lines(frame), "Socket writes: 1"),
        "Completed lifecycle must keep invalid and unselected generated cases distinct from confirmed socket writes.");
    require(contains(screen_lines(frame), "Not selected") && !contains(screen_lines(frame), "Outside range"),
        "An unselected case must not appear to have a transmission outcome.");

    click(ui, frame, "E Save results");
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type(ui, (directory.root / "campaigns" / "experiment.json").string());
    ui.key('\r');
    require(std::filesystem::exists(directory.root / "campaigns" / "experiment.json"), "Experiment results must use the existing evidence format.");
    ui.escape(keys[8]);
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Open file");
    frame = ui.render(120, 36);
    require(contains(screen_lines(frame), "Saved experiment 1") && contains(screen_lines(frame), "read-only") &&
            contains(screen_lines(frame), "Socket written") && !contains(screen_lines(frame), variants.snapshot()->id),
        "Saved results must reopen as concise historical case summaries without raw provenance by default.");
    for (const auto columns : {80, 120, 160}) {
        assert_layout(screen_lines(ui.render(columns, 24)), 24, columns);
    }
    require(queued == 1 && fixture.sends == 0 && fixture.script_runs == 0,
        "Saving, reopening and resizing results must never execute an experiment or send the source draft.");
}

void test_file_mouse_opening() {
    FileDirectory directory;
    std::ofstream(directory.root / "scripts/first.m1t") << "# first script\nwait 1\n";
    std::ofstream(directory.root / "scripts/second.m1t") << "# second script\nwait 2\n";
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.refresh();
    ui.escape(keys[3]);
    auto frame = ui.render(80, 24);
    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Saved scripts") && !contains(screen_lines(frame), "# second script"),
        "A single click must select a script without opening it.");

    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Script buffer") && contains(screen_lines(frame), "# second script") && fixture.script_runs == 0,
        "A double-click must open the exact selected script without running it.");

    ui.key('e');
    type(ui, "# unsaved ");
    ui.key(5);
    ui.key('f');
    frame = ui.render(80, 24);
    click(ui, frame, "first.m1t");
    click(ui, frame, "first.m1t");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Unsaved edits: save or discard") && contains(screen_lines(frame), "*unsaved*"),
        "Double-click loading must honor the existing unsaved-buffer guard.");

    ui.key('f');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "# unsaved # second script"), "A blocked double-click must retain the exact edited script buffer.");

    ui.key('d');
    ui.key('y');
    ui.key('f');
    frame = ui.render(80, 24);
    click(ui, frame, "first.m1t");
    click(ui, frame, "first.m1t");

    require(contains(screen_lines(ui.render(80, 24)), "# first script"), "Two complete clicks received before redraw must open the intended file once.");

    ui.key('f');
    frame = ui.render(120, 40);
    click(ui, frame, "first.m1t");
    ui.key('j');
    frame = ui.render(120, 40);
    click(ui, frame, "first.m1t");

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Keyboard navigation must break a pending double-click.");

    click(ui, ui.render(120, 40), "second.m1t");

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Clicks on two different files must only change selection.");

    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Two clicks outside the double-click interval must not open a file.");

    ui.key('f');
    ui.key('f');
    frame = ui.render(120, 40);
    const auto pressed = mouse_at(frame, "second.m1t", 0);
    ui.mouse(pressed);
    ui.render(120, 40);
    ui.mouse(pressed);

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Repeated press reports without release must not count as a double-click.");

    ui.mouse(mouse_at(frame, "second.m1t", 32));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Dragging must cancel a pending double-click.");

    ui.key('f');
    ui.key('f');
    frame = ui.render(120, 40);
    ui.mouse(mouse_at(frame, "second.m1t", 4));
    ui.mouse(mouse_at(frame, "second.m1t", 4));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains(screen_lines(ui.render(120, 40)), "Saved scripts"), "Shift-selection must never count toward file opening.");

    ui.render(80, 24);
    click(ui, ui.render(80, 24), "second.m1t");

    require(contains(screen_lines(ui.render(80, 24)), "Saved scripts"), "Resizing must break a pending double-click.");

    ui.render(40, 10);
    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);
    click(ui, frame, "second.m1t");

    require(contains(screen_lines(ui.render(80, 24)), "Saved scripts"), "An undersized terminal must invalidate old file click targets.");

    ui.mouse(mouse_at(ui.render(80, 24), "Saved scripts", 0));
    click(ui, ui.render(80, 24), "second.m1t");

    require(contains(screen_lines(ui.render(80, 24)), "Saved scripts"), "Clicking outside the file rows must break a pending double-click.");
    require(fixture.script_runs == 0 && fixture.sends == 0, "File selection and opening must never run scripts or send drafts.");
}

void test_packet_filter_controls_and_pins() {
    Fixture fixture;
    auto server_packet = packet(2, 1);
    server_packet.original.context.direction = PacketDirection::ServerToClient;
    server_packet.original.identifier = 0x0a;
    fixture.history.record(server_packet);
    auto ui = fixture.workspace();
    ui.refresh();
    auto frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Sending: ready") && !contains(screen_lines(frame), "Encryption:"),
        "Packet browsing must show sending readiness without repeating technical status.");

    click(ui, frame, "Ctrl+F Filters");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Display filters") && contains(screen_lines(frame), "f Packet ID") && contains(screen_lines(frame), "o Source"),
        "Display-filter controls must be reachable by mouse at minimum terminal size.");

    click(ui, frame, "f Packet ID");
    type(ui, "0x34");
    ui.key('\r');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "ID 0x34") && !contains(screen_lines(frame), "2 s2c"),
        "A mouse-opened packet-ID filter must change only the displayed packet list.");

    click(ui, frame, "d Direction");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "client to server"), "Direction filters must explain their routing in words.");

    click(ui, frame, "d Direction");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No packets match these display filters."),
        "Combining ID and direction filters must show an empty list without selecting a placeholder row.");

    click(ui, frame, "Ctrl+F Done");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No packets match these display filters."), "A filtered empty packet view must explain how to recover.");

    ui.key(6);
    frame = ui.render(80, 24);
    click(ui, frame, "a Clear filters");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "1 c2s") && contains(screen_lines(frame), "2 s2c") && fixture.history.snapshot({}).entries.size() == 2,
        "Clearing display filters must restore retained packets without mutating history.");

    click(ui, frame, "x Hidden types");
    ui.back();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Ctrl+F Done"), "Esc must cancel filter input before closing the filter controls.");

    ui.key('?');
    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "Ctrl+F Done"), "Esc from contextual help must restore the filter controls.");

    ui.back();
    frame = ui.render(80, 24);
    click(ui, frame, "b Pin");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[pin]") && contains(screen_lines(frame), "b Unpin"), "The selected packet must visibly show whether it is pinned.");

    click(ui, frame, "B Pinned");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Pinned packets | Temporary") && contains(screen_lines(frame), "expire") &&
            !contains(screen_lines(frame), "Space Follow live"),
        "Pinned views must explain their session lifetime and omit ineffective live/pause controls.");

    click(ui, frame, "b Unpin");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No matching pins.") && fixture.sends == 0 && fixture.script_runs == 0,
        "Unpinning the last packet must leave a usable empty view without a network action.");
}

void test_packet_subsections() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    auto frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[1 Live]") && contains(screen_lines(frame), "2 Hidden") && contains(screen_lines(frame), "3 Watchlist"),
        "F1 must expose clickable subsections at minimum terminal size.");

    click(ui, frame, "w Watch type");
    ui.key('h');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No packets match these display filters."), "Hiding must remove the selected type from Live.");

    click(ui, frame, "2 Hidden");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[2 Hidden]") && contains(screen_lines(frame), "c2s 0x34") && !contains(screen_lines(frame), "n New draft"),
        "Hidden must display type rules and omit packet-only actions.");

    ui.key('n');
    ui.key('u');

    require(fixture.drafts.snapshot().empty(), "Packet shortcuts on type lists must never use a stale packet selection.");

    click(ui, ui.render(80, 24), "3 Watchlist");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[3 Watchlist]") && contains(screen_lines(frame), "Watched types | 1/32"),
        "Watchlist must show the selected packet type.");

    click(ui, frame, "Enter Open traffic");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Following watched traffic") && contains(screen_lines(frame), "1 c2s"),
        "Opening a watched type must show its traffic even when hidden from Live.");

    click(ui, frame, "u Bytes");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Bytes | Read-only snapshot | sequence 1"), "The Bytes action must open the selected watched packet.");

    ui.back();

    frame = ui.render(80, 24);
    require(contains(screen_lines(frame), "Watched traffic paused") && contains(screen_lines(frame), "#1 | c2s"),
        "Closing the inspector must return to the watched stream and preserve the selected packet.");

    require(contains(screen_lines(frame), "Enter Inspect"), "Watched traffic must advertise the same inspection action as a packet row.");
    ui.key('\r');
    require(contains(screen_lines(ui.render(80, 24)), "Bytes | Read-only snapshot"),
        "Enter in watched traffic must inspect the packet, consistently with Live and double-click.");
    ui.back();
    ui.back();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Watched types | 1/32"), "Esc must return watched traffic to the type list first.");

    click(ui, frame, "W Edit watchlist");
    ui.key(21);
    type(ui, "s2c:0x0a,c2s:0x34");
    ui.paste('3');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Watch Play IDs:") && !contains(screen_lines(frame), "[3 Watchlist]"),
        "Subsections must disappear while editing; pasted action keys remain input.");

    ui.key(127);
    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Watched types | 2/32"), "Applying a watchlist edit must update only its rule list.");

    ui.escape("\x1b[B");
    ui.render(80, 24);
    ui.key('r');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Watched types | 1/32") && !contains(screen_lines(frame), "c2s 0x34"),
        "Removing a watched row must target the mouse/keyboard selection.");

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        for (const unsigned char section : {'1', '2', '3'}) {
            ui.key(section);
            ui.refresh();
            const auto lines = screen_lines(ui.render(dimensions.first, dimensions.second));
            assert_layout(lines, dimensions.second, dimensions.first);

            require(contains(lines, "1 Live") && contains(lines, "2 Hidden") && contains(lines, "3 Watchlist"),
                "All subsection controls must remain visible at supported sizes.");
        }
    }
    ui.key('2');
    frame = ui.render(80, 24);
    click(ui, frame, "r Show selected");
    ui.key('1');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "1 c2s") && fixture.history.snapshot({}).entries.size() == 1,
        "Restoring a hidden rule must reveal its retained traffic without changing history.");

    ui.key('3');
    ui.key('c');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No watched packet types."), "Clearing watches must leave a usable empty list.");

    ui.key('\r');
    ui.key('n');

    require(fixture.drafts.snapshot().empty() && fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Type management and an empty watchlist must not create drafts or trigger network actions.");

    ui.back();
    ui.refresh();

    require(contains(screen_lines(ui.render(80, 24)), "[1 Live]"), "Esc from a type list must return to Live.");
}

void test_packet_catalog_workflow() {
    Fixture fixture;
    for (uint64_t sequence = 2; sequence < 150; ++sequence) {
        auto unrelated = packet(sequence, 0);
        unrelated.original.context.direction = PacketDirection::ServerToClient;
        unrelated.original.identifier = 0x0a;
        fixture.history.record(unrelated);
    }
    auto ui = fixture.workspace();
    ui.refresh();
    auto frame = ui.render(80, 24);
    click(ui, frame, "4 Catalog");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[4 Catalog]") && contains(screen_lines(frame), "Reference: 772"),
        "F1 must expose the selected session's protocol catalog by mouse.");

    click(ui, frame, "/ Search");
    type(ui, "HELD_ITEM");
    ui.paste('4');
    ui.key(127);
    ui.escape(keys[1]);
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Catalog search:") && contains(screen_lines(frame), "Finish the edit"),
        "Catalog input must prevent workspace switches and treat pasted subsection keys as text.");

    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Play c2s 0x34 held_item_slot") && contains(screen_lines(frame), "Play s2c"),
        "Catalog search must be case-insensitive and preserve opposite-direction types.");

    click(ui, frame, "t Create template");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[template]") && fixture.drafts.find(1)->source_sequence == 0 &&
            fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{0}},
        "Template creation must create a labeled local draft with valid placeholder bytes and no invented source packet.");
    require(contains(screen_lines(frame), "Review its defaults") && fixture.sends == 0, "Template creation must explain placeholder values and send nothing.");

    ui.key('J');
    ui.key(21);
    type(ui, "{\"slotId\":5}");
    ui.key(19);

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0,
        "A catalog template must be editable through the existing JSON editor without sending.");

    ui.escape(keys[0]);
    ui.key('4');
    ui.key('n');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[F2 Repeater]") && fixture.drafts.find(2)->source_sequence == 1,
        "Creating from retained history must find the requested type before snapshot limits, not reuse the last Live selection.");

    ui.escape(keys[0]);
    ui.key('4');
    ui.key('/');
    ui.key(21);
    type(ui, "keep_alive");
    ui.key('\r');
    ui.key('n');

    require(contains(screen_lines(ui.render(80, 24)), "No retained example") && fixture.drafts.snapshot().size() == 2,
        "Missing retained examples must leave the catalog open without creating a blank packet.");

    ui.key('p');
    ui.key(21);
    type(ui, "47");
    ui.key('\r');
    ui.key('n');
    ui.key('t');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Reference: 47") && fixture.drafts.snapshot().size() == 2,
        "Browsing another protocol must not create drafts for the current session.");

    ui.key('p');
    ui.key(21);
    type(ui, "999999");
    ui.key('\r');

    require(contains(screen_lines(ui.render(80, 24)), "Choose a supported protocol"),
        "Invalid catalog protocol input must keep the edit open and explain the error.");

    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "Reference: 47"), "Cancelling invalid protocol input must preserve the reference protocol.");

    ui.key('P');
    ui.key('a');
    ui.key('s');
    ui.key('d');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "State: Handshake") && contains(screen_lines(frame), "Handshake c2s 0x0 handshake"),
        "Phase and direction filters must include known non-Play types.");

    ui.key('n');
    ui.key('t');

    require(fixture.drafts.snapshot().size() == 2, "Non-Play catalog types must remain reference-only.");

    ui.key('s');
    ui.key('d');

    require(contains(screen_lines(ui.render(80, 24)), "Status s2c 0x0 status_response"),
        "Direction and phase filtering must combine without mixing identical IDs.");

    ui.key('a');
    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        frame = ui.render(dimensions.first, dimensions.second);
        assert_layout(screen_lines(frame), dimensions.second, dimensions.first);

        require(contains(screen_lines(frame), "4 Catalog") && contains(screen_lines(frame), "/ Search") && contains(screen_lines(frame), "t Create template"),
            "Catalog navigation and actions must remain visible at supported sizes.");
    }
    ui.key('/');
    type(ui, "no_such_packet_type");
    ui.key('\r');
    ui.key('n');
    ui.key('t');

    require(contains(screen_lines(ui.render(80, 24)), "No packet types match") && fixture.drafts.snapshot().size() == 2,
        "Empty search results must not create drafts from a stale catalog selection.");

    ui.key('a');
    fixture.sessions.back().protocol = 999999;
    ui.refresh();

    require(contains(screen_lines(ui.render(80, 24)), "No catalog for this protocol."), "Unknown negotiated protocols must not fall back to protocol 772.");

    fixture.sessions.back().protocol = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
    fixture.sessions.back().state = ProtocolState::Login;
    ui.refresh();
    ui.key('/');
    type(ui, "held_item_slot");
    ui.key('\r');
    ui.key('t');

    require(fixture.drafts.snapshot().size() == 2, "A matching protocol in the wrong connection phase must not allow draft creation.");

    fixture.sessions.clear();
    ui.refresh();
    ui.key('t');
    ui.key('n');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "held_item_slot") && fixture.drafts.snapshot().size() == 2,
        "Catalog browsing must remain available offline while draft creation requires a session.");
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Catalog reference, filters and local drafts must never trigger network, interception or script actions.");

    ui.back();

    require(contains(screen_lines(ui.render(80, 24)), "[1 Live]"), "Esc from Catalog must return to Live.");
}

struct PaneDivider {
    int x;
    int y;
    bool stacked;
};

PaneDivider pane_divider(const string& frame) {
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

string pointer(int flags, int x, int y, bool released = false) {
    return "\x1b[<" + std::to_string(flags) + ';' + std::to_string(x + 1) + ';' + std::to_string(y + 1) + (released ? 'm' : 'M');
}

void test_remaining_workspace_layouts() {
    FileDirectory directory;
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.refresh();
    for (const size_t columns : {80, 100, 120, 180}) {
        for (size_t index = 2; index < keys.size(); ++index) {
            ui.escape(keys[index]);
            ui.refresh();
            if (index == 8) {
                ui.key('i');
            }
            const auto frame = ui.render(columns, 24);
            const auto screen = screen_lines(frame);
            assert_layout(screen, 24, columns);

            require(contains(screen, "? Help"), "Every remaining workspace must retain a visible help action at minimum height.");

            if (index == 4 || index == 5 || index == 8) {
                require(pane_divider(frame).stacked == (columns < 110), "Entity, Server and Runs lists must stack at narrow widths and split at wide widths.");
            }
        }
    }
    ui.escape(keys[2]);
    auto frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Known packet types") && contains(screen_lines(frame), "Enter Review rule"),
        "An idle Intercept view must expose packet selection and an explicit Arm action.");

    require(!contains(screen_lines(frame), "f Forward"), "An empty Intercept view must not offer a held-packet decision.");
    ui.key('f');

    require(fixture.interception_commands == 0, "An unavailable Forward shortcut must not issue an interception command.");

    ui.escape(keys[3]);
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No saved scripts."), "An empty Scripts directory must explain how to create a script.");

    require(!contains(screen_lines(frame), "r Run"), "The file list must offer file actions rather than an irrelevant Run button.");
    ui.key('r');

    require(fixture.script_runs == 0, "The file browser must never execute an unopened script.");

    ui.key('t');

    require(contains(screen_lines(ui.render(80, 24)), "No execution trace retained."), "An empty run trace must explain its state.");

    ui.escape(keys[6]);

    require(
        contains(screen_lines(ui.render(80, 24)), "Application output (all connections)"), "Logs must identify their scope independently of the selected session.");

    ui.escape(keys[4]);
    fixture.sessions.clear();
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No Minecraft connection selected.") && contains(screen_lines(frame), "Entity snapshots were cleared."),
        "A disconnected Entity view must show both an empty list and the reason.");
    require(fixture.sends == 0 && fixture.script_runs == 0 && fixture.interception_commands == 0, "Layout and empty-state navigation must remain passive.");
}

void drag_divider(TuiWorkspace& ui, const PaneDivider& divider, int distance, bool release = true) {
    ui.mouse(pointer(0, divider.x, divider.y));
    ui.mouse(pointer(32, divider.x + (divider.stacked ? 0 : distance), divider.y + (divider.stacked ? distance : 0)));
    if (release) {
        ui.mouse(pointer(0, divider.x + (divider.stacked ? 0 : distance), divider.y + (divider.stacked ? distance : 0), true));
    }
}

void test_pane_dragging_and_preferences() {
    Fixture fixture;
    fixture.history.record(packet(2, 1));
    fixture.history.record(packet(3, 2));
    FileDirectory directory;
    const auto preferences_file = directory.root / "workbench.json";
    auto ui = fixture.workspace();
    ui.set_preferences_file(preferences_file);
    ui.refresh();
    ui.key('4');
    const auto original_catalog = pane_divider(ui.render(120, 40));
    ui.key('1');
    ui.refresh();
    auto frame = ui.render(120, 40);
    const auto original = pane_divider(frame);

    require(!original.stacked, "Wide packet panes must expose a vertical divider.");

    drag_divider(ui, original, 18, false);

    require(!std::filesystem::exists(preferences_file), "Dragging must not write preferences before release.");

    ui.mouse(pointer(0, original.x + 18, original.y, true));
    frame = ui.render(120, 40);
    const auto wide = pane_divider(frame);

    require(wide.x >= original.x + 15 && contains(screen_lines(frame), "Following live traffic"),
        "A divider drag must resize the panes without pausing or selecting traffic.");

    const auto saved = m1tmc::load_tui_preferences(preferences_file);

    require(saved && saved->panes.at("packets.live").width_percent.has_value(), "Releasing the divider must persist this view's width proportion.");

    drag_divider(ui, wide, -10, false);
    ui.key(27);

    require(pane_divider(ui.render(120, 40)).x == wide.x && m1tmc::load_tui_preferences(preferences_file) == *saved,
        "Esc must restore an unfinished drag without navigating or saving it.");

    ui.mouse(pointer(4, wide.x, wide.y));
    ui.mouse(pointer(36, wide.x - 10, wide.y));
    ui.mouse(pointer(4, wide.x - 10, wide.y, true));

    require(pane_divider(ui.render(120, 40)).x == wide.x, "Shift selection gestures on a border must not start pane resizing.");

    drag_divider(ui, wide, 30);
    frame = ui.render(120, 40);

    require(pane_divider(frame).x <= 95, "Dragging toward the edge must preserve the other pane's minimum width.");

    ui.key('4');
    frame = ui.render(120, 40);
    const auto catalog = pane_divider(frame);

    require(catalog.x == original_catalog.x, "Catalog must keep its own width rather than inherit Live's drag.");

    drag_divider(ui, catalog, -12);
    const auto catalog_size = m1tmc::load_tui_preferences(preferences_file)->panes.at("packets.catalog");
    ui.key('1');
    frame = ui.render(80, 24);
    const auto narrow = pane_divider(frame);

    require(narrow.stacked, "Narrow packet views must resize their horizontal divider.");

    drag_divider(ui, narrow, 1);
    frame = ui.render(80, 24);

    require(pane_divider(frame).y == narrow.y + 1, "A one-row divider drag must change stacked panes by exactly one row despite percentage rounding.");

    const auto orientations = m1tmc::load_tui_preferences(preferences_file);

    require(orientations && orientations->panes.at("packets.live").width_percent && orientations->panes.at("packets.live").height_percent,
        "Width and height preferences must coexist for the same view.");

    frame = ui.render(120, 40);
    const auto restored_wide = pane_divider(frame);
    drag_divider(ui, restored_wide, -8, false);
    ui.render(80, 24);

    require(m1tmc::load_tui_preferences(preferences_file) == *orientations, "A terminal resize must cancel an unfinished drag without saving it.");

    frame = ui.render(120, 40);

    require(pane_divider(frame).x == restored_wide.x, "Returning to a wide terminal must restore the saved width proportion.");

    auto reloaded = fixture.workspace();
    reloaded.set_preferences_file(preferences_file);
    reloaded.refresh();

    require(pane_divider(reloaded.render(120, 40)).x == restored_wide.x, "A new workbench must reload saved pane proportions.");

    frame = ui.render(120, 40);
    click(ui, frame, "? Help");
    frame = ui.render(120, 40);
    click(ui, frame, "Ctrl+L Layout");
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "Layout controls") && contains(screen_lines(frame), "r Reset pane sizes"),
        "Layout reset and color controls must be available by mouse.");

    click(ui, frame, "r Reset pane sizes");
    frame = ui.render(120, 40);

    require(pane_divider(frame).x == original.x, "Reset must restore the current view's default pane width.");

    ui.key('?');
    ui.back();
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "Layout controls"), "Esc from help must restore open layout controls first.");

    click(ui, frame, contains(screen_lines(frame), "c Packet colors: on") ? "c Packet colors: on" : "c Packet colors: off");
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "c Packet colors: off"), "The packet color toggle must show its current state.");

    const auto reset = m1tmc::load_tui_preferences(preferences_file);

    require(reset && !reset->packet_colors && !reset->panes.contains("packets.live") && reset->panes.at("packets.catalog") == catalog_size,
        "Reset and color changes must persist while preserving other views' proportions.");

    ui.back();
    frame = ui.render(120, 40);

    require(!contains(screen_lines(frame), "Layout controls") && contains(screen_lines(frame), "[1 Live]"),
        "Esc must close layout controls before leaving the current view.");

    const auto before = pane_divider(frame);
    drag_divider(ui, before, 8, false);
    ui.escape(keys[1]);
    ui.escape(keys[0]);

    require(pane_divider(ui.render(120, 40)).x == original.x, "Switching workspaces must cancel an active drag without leaking its temporary size.");

    frame = ui.render(120, 40, 2);
    const auto shifted = pane_divider(frame);
    ui.mouse(pointer(0, shifted.x, shifted.y + 2), 2);
    ui.mouse(pointer(32, shifted.x + 8, shifted.y + 2), 2);
    ui.key(27);

    require(pane_divider(ui.render(120, 40, 2)).x == shifted.x, "Divider hit testing must subtract the outer Home/Workbench navigation rows.");

    frame = ui.render(120, 40);
    const auto edge = pane_divider(frame);
    drag_divider(ui, edge, 8, false);
    ui.mouse(pointer(32, 1000, edge.y));

    require(pane_divider(ui.render(120, 40)).x == edge.x, "Moving outside the rendered terminal must cancel divider capture and restore its original size.");
    require(fixture.drafts.snapshot().empty() && fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
        "Presentation changes must not create drafts or trigger network actions.");
}

void test_byte_divider_preferences() {
    Fixture fixture;
    auto large = packet(2, 1);
    large.original.identifier = 32767;
    large.original.payload.assign(4096, byte{0x41});
    fixture.history.record(large);
    FileDirectory directory;
    const auto preferences_file = directory.root / "workbench.json";
    auto ui = fixture.workspace();
    ui.set_preferences_file(preferences_file);
    ui.refresh();
    const auto packets = pane_divider(ui.render(160, 40));
    ui.key('u');
    auto frame = ui.render(160, 40);
    const auto original = pane_divider(frame);
    ui.mouse(mouse_at(frame, "00000000", 65));
    frame = ui.render(160, 40);
    require(!contains(screen_lines(frame), "00000000") && contains(screen_lines(frame), "Payload offset 0"),
        "Wheeling in read-only bytes must preserve selection while moving the visible grid.");
    ui.escape("\x1b[C");
    frame = ui.render(160, 40);
    require(contains(screen_lines(frame), "00000000") && contains(screen_lines(frame), "Payload offset 1"),
        "Keyboard navigation must reveal the selected byte again.");
    drag_divider(ui, original, 8);
    frame = ui.render(160, 40);
    require(pane_divider(frame).x == original.x + 8 && m1tmc::load_tui_preferences(preferences_file)->panes.contains("bytes"),
        "Read-only byte dividers must resize and save through the shared preference store.");
    ui.key('u');
    require(pane_divider(ui.render(160, 40)).x == packets.x, "Byte proportions must not change the packet workspace layout.");
    ui.key('n');
    ui.render(160, 40);
    ui.key('u');
    frame = ui.render(160, 40);
    require(pane_divider(frame).x == original.x + 8, "Repeater bytes must reuse the saved inspector proportion.");
    const auto edge = pane_divider(frame);
    ui.key('e');
    frame = ui.render(160, 40);
    require(ui.caret().has_value(), "The editable grid must retain its cursor before resizing.");
    const auto before_edit = m1tmc::load_tui_preferences(preferences_file)->panes.at("bytes").width_percent;
    drag_divider(ui, edge, -8);
    frame = ui.render(160, 40);
    require(ui.caret().has_value(), "Divider resizing during byte editing must preserve the cursor.");
    require(m1tmc::load_tui_preferences(preferences_file)->panes.at("bytes").width_percent < before_edit,
        "Divider resizing during byte editing must save the new width.");
    require(fixture.drafts.find(1)->packet.payload == large.original.payload && fixture.sends == 0,
        "Divider resizing during byte editing must preserve the draft without sending.");
    ui.key(27);
    frame = ui.render(80, 24);
    const auto stacked = pane_divider(frame);
    require(stacked.stacked, "Byte details must stack on an 80-column terminal.");
    drag_divider(ui, stacked, 1);
    ui.render(80, 24);
    require(m1tmc::load_tui_preferences(preferences_file)->panes.at("bytes").height_percent.has_value(),
        "Byte panes must save narrow-terminal height separately from width.");
}

void test_packet_and_repeater_responsive_layout() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
        ui.key(6);
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
        ui.back();
    }
    ui.escape(keys[1]);
    auto frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "No local drafts for this connection.") && contains(screen_lines(frame), "v Open packets"),
        "An empty Repeater must offer a readable first-draft workflow and a clickable packet-list action.");

    click(ui, frame, "v Open packets");
    ui.key('n');
    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
    }
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "[original]") && contains(screen_lines(frame), "Sending: ready") && contains(screen_lines(frame), "Edits stay local"),
        "Repeater must distinguish source bytes, connection readiness and local editing.");
    require(contains(screen_lines(frame), "slotId: 0") && !contains(screen_lines(frame), "Last send: none"),
        "At 80 columns the draft field must be visible without scrolling past duplicate status.");

    ui.key('e');
    ui.key(21);
    type(ui, "0005");
    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Saved to draft") && fixture.sends == 0 && fixture.drafts.find(1)->packet.payload.back() == byte{5},
        "Grid Apply must validate and save to the draft without sending.");
    ui.key('u');
    frame = ui.render(80, 24);
    require(contains(screen_lines(frame), "[edited]"), "Returning from bytes must refresh the draft's edited badge.");

    ui.key('c');
    frame = ui.render(120, 40);

    require(
        contains(screen_lines(frame), "Original vs edited") && contains(screen_lines(frame), "c Show edited"), "Comparison must have a clear return action.");

    ui.key('r');

    require(
        contains(screen_lines(ui.render(80, 24)), "[original]") && fixture.sends == 0, "Resetting a draft must restore its original badge without sending.");
}

void test_scrolled_file_mouse_opening() {
    FileDirectory directory;
    for (int index = 100; index < 140; ++index) {
        std::ofstream(directory.root / "scripts" / ("script-" + std::to_string(index) + ".m1t")) << "# opened " << index << '\n';
    }
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.refresh();
    ui.escape(keys[3]);
    ui.navigate(20);
    auto frame = ui.render(80, 24, 2);
    string target;
    for (const auto& line : screen_lines(frame)) {
        const auto start = line.find("script-");
        if (start != string::npos) {
            target = line.substr(start, 14);
            break;
        }
    }

    require(!target.empty() && target != "script-120.m1t", "The scrolled file fixture must expose an unselected row.");

    const auto before = mouse_at("\n\n" + frame, target, 0);
    ui.mouse(before, 2);
    auto release = before;
    release.back() = 'm';
    ui.mouse(release, 2);
    ui.refresh();
    frame = ui.render(80, 24, 2);

    require(mouse_at("\n\n" + frame, target, 0) == before, "Selecting a visible file must keep its scrolled row stationary for the second click.");

    ui.mouse(before, 2);
    ui.mouse(release, 2);
    frame = ui.render(80, 24, 2);

    require(contains(screen_lines(frame), "# opened " + target.substr(7, 3)) && fixture.script_runs == 0,
        "Double-click opening must survive refreshes, scrolling and the application header offset.");
}

void test_campaign_file_mouse_opening() {
    FileDirectory directory;
    const auto recipe = m1tmc::parse_packet_mutation_recipe("field slotId 0,1");

    require(recipe.has_value(), "The saved settings fixture must parse.");

    const m1tmc::PacketCampaignSettings settings{*recipe, {1, 2, 250, 7500, 500}};

    require(
        m1tmc::save_packet_campaign_settings(directory.root / "campaigns/settings.json", settings).has_value(), "The saved settings fixture must be written.");

    m1tmc::PacketCampaignSnapshot saved;
    saved.run_id = 9;
    saved.session = 2;
    saved.batch_id = "saved-mouse-run";
    saved.context = packet(1, 0).original.context;
    saved.source_sequence = 1;
    saved.status = m1tmc::PacketCampaignStatus::Stopped;
    saved.cases.resize(1);
    saved.cases.front().index = 1;

    require(m1tmc::save_packet_campaign_evidence(directory.root / "campaigns/run.json", saved).has_value(), "The saved run fixture must be written.");

    std::ofstream(directory.root / "campaigns/invalid.json") << "invalid json";
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_mutations({}, directory.root / "scripts");
    ui.refresh();
    ui.escape(keys[8]);
    auto frame = ui.render(120, 40);
    click(ui, frame, "settings.json");
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "Saved files") && !contains(screen_lines(frame), "Runs | experiment settings"),
        "A single click in Runs must only select a saved file.");

    click(ui, frame, "settings.json");
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "Runs | experiment settings") && contains(screen_lines(frame), "field slotId 0,1"),
        "Double-clicking Runs settings must open the saved content read-only.");

    ui.key('l');
    frame = ui.render(120, 40);
    click(ui, frame, "run.json");
    click(ui, frame, "run.json");
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "Saved experiment 9") && contains(screen_lines(frame), "1     Not attempted"),
        "Double-clicking a saved run must open its retained cases.");

    click(ui, frame, "1     Not attempted");
    click(ui, frame, "1     Not attempted");

    require(contains(screen_lines(ui.render(120, 40)), "Saved experiment 9"), "Campaign case rows must not act as file-opening targets.");

    ui.key('l');
    frame = ui.render(80, 24);
    click(ui, frame, "invalid.json");
    click(ui, frame, "invalid.json");
    frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "Saved files") && contains(screen_lines(frame), "Invalid"),
        "An invalid saved file must report its load error and keep the file list usable.");
    require(fixture.script_runs == 0 && fixture.sends == 0 && fixture.drafts.snapshot().empty(),
        "Opening saved settings or invalid files must never apply settings, create drafts or send packets.");
}

void test_mouse_navigation_and_actions() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    const auto initial = ui.render(120, 30);
    ui.mouse(mouse_at(initial, "F2 Repeater", 35));
    const auto hovered = ui.render(120, 30);

    require(hovered != initial && contains(screen_lines(hovered), "[F1 Packets]"), "Hover must highlight a workspace tab without changing pages.");
    require(fixture.sends == 0 && fixture.drafts.snapshot().empty(), "Hover must never create drafts or send packets.");

    click(ui, hovered, "F2 Repeater");
    const auto empty_repeater = ui.render(120, 30);

    require(contains(screen_lines(empty_repeater), "[F2 Repeater]"), "Mouse clicks must open the corresponding workspace.");

    require(!contains(screen_lines(empty_repeater), "s Send once"), "An empty Repeater must not offer an unusable send action.");
    ui.key('s');

    require(fixture.sends == 0, "A disabled send button must not act when there is no draft.");

    click(ui, ui.render(120, 30), "F1 Packets");
    click(ui, ui.render(120, 30), "n New draft");

    require(fixture.drafts.snapshot().size() == 1 && fixture.sends == 0, "The Draft button must create a local draft without sending.");

    click(ui, ui.render(120, 30), "e Hex");
    const auto editing = ui.render(120, 30);
    click(ui, editing, "F3 Intercept");
    const auto blocked = screen_lines(ui.render(120, 30));

    require(contains(blocked, "[F2 Repeater]") && contains(blocked, "Finish the edit"),
        "Mouse navigation must preserve unfinished edits and explain why the switch was blocked.");

    click(ui, ui.render(120, 30), "Esc Cancel");
    click(ui, ui.render(120, 30), "u Back");
    click(ui, ui.render(120, 30), "s Send once");
    auto confirmation = ui.render(120, 30);

    require(contains(screen_lines(confirmation), "SEND draft 1") && fixture.sends == 0,
        "The Send button must open the existing confirmation without transmitting.");

    ui.mouse(mouse_at(confirmation, "Enter Send once", 32));

    require(fixture.sends == 0, "Dragging over a confirmation button must not transmit.");

    click(ui, confirmation, "Enter Send once");

    require(fixture.sends == 1 && fixture.last_send_session == fixture.sessions.back().number,
        "Confirming by mouse must send exactly once to the selected session.");

    ui.mouse(mouse_at(confirmation, "Enter Send once", 0));

    require(fixture.sends == 1, "An additional press before redraw must not reuse a consumed send confirmation.");

    const auto valid = ui.render(120, 30);
    ui.render(40, 10);
    click(ui, valid, "s Send once");

    require(fixture.sends == 1, "A resize fallback must invalidate old button hit boxes.");
}

void test_small_terminal_and_row_selection() {
    Fixture fixture;
    fixture.history.record(packet(2, 1));
    fixture.history.record(packet(3, 2));
    auto ui = fixture.workspace();
    ui.refresh();
    const auto small = screen_lines(ui.render(80, 24, 2));
    assert_layout(small, 22, 80);

    require(small.size() == 22 && contains(small, "F7 Runs") && contains(small, "n New draft"),
        "An 80x24 terminal must retain workspace navigation and actions below the two-row header.");

    const auto wide = ui.render(120, 30);

    require(screen_lines(wide).front().contains("F7 Runs"), "All nine tabs must fit one row in a 120-column terminal.");

    ui.mouse(mouse_at(wide, "1 c2s", 35));

    require(fixture.drafts.snapshot().empty(), "Hovering a packet row must only change its presentation.");

    click(ui, ui.render(120, 30), "1 c2s");
    const auto selected = ui.render(120, 30);

    require(contains(screen_lines(selected), "#1 | c2s"), "Clicking a packet row must inspect that exact original packet.");

    click(ui, selected, "n New draft");

    require(fixture.drafts.snapshot().size() == 1 && fixture.drafts.find(1)->source_sequence == 1 && fixture.sends == 0,
        "Draft creation must use the mouse-selected packet and send nothing.");
}

void test_packet_list_viewport() {
    Fixture fixture;
    constexpr uint64_t packet_count = 80;
    for (uint64_t sequence = 2; sequence <= packet_count; ++sequence) {
        fixture.history.record(packet(sequence, 0));
    }
    auto ui = fixture.workspace();
    ui.refresh();
    ui.render(120, 30);
    ui.navigate(35);
    auto frame = ui.render(120, 30);
    vector<uint64_t> visible;
    for (uint64_t sequence = packet_count; sequence > 0; --sequence) {
        if (contains(screen_lines(frame), " " + std::to_string(sequence) + " c2s")) {
            visible.push_back(sequence);
        }
    }
    require(visible.size() > 4, "The packet viewport fixture must contain several visible rows.");
    const auto middle = visible[visible.size() / 2];
    const auto label = std::to_string(middle) + " c2s";
    const auto position = mouse_at(frame, label, 0);
    ui.mouse(position);
    frame = ui.render(120, 30);
    require(mouse_at(frame, label, 0) == position, "Selecting a visible middle packet must preserve its screen position.");
    require(contains(screen_lines(frame), "#" + std::to_string(middle) + " | c2s"),
        "Mouse selection must update packet details.");
    require(contains(screen_lines(frame), ">  " + label), "Mouse selection must highlight the selected packet.");

    fixture.history.record(packet(packet_count + 1, 0));
    ui.refresh();
    frame = ui.render(120, 30);
    require(mouse_at(frame, label, 0) == position, "New traffic must not move a paused packet viewport.");

    ui.mouse(mouse_at(frame, label, 65));
    frame = ui.render(120, 30);
    require(mouse_at(frame, label, 0) != position, "The mouse wheel must scroll the packet viewport.");
    require(contains(screen_lines(frame), "#" + std::to_string(middle) + " | c2s"),
        "Manual scrolling must preserve the selected packet and its details.");

    const auto bottom = visible.back() - 1;
    ui.navigate(static_cast<int>(middle - bottom));
    frame = ui.render(120, 30);
    const auto boundary = std::to_string(bottom) + " c2s";
    const auto before = mouse_at(frame, boundary, 0);
    ui.escape("\x1b[B");
    frame = ui.render(120, 30);
    const auto after = mouse_at(frame, std::to_string(bottom - 1) + " c2s", 0);
    require(after == before, "Keyboard navigation below the viewport must reveal the next packet at the bottom row.");
    require(contains(screen_lines(frame), "#" + std::to_string(bottom - 1) + " | c2s"),
        "Keyboard navigation must update packet details.");

    const auto top = visible.front() - 2;
    ui.navigate(static_cast<int>(bottom - 1) - static_cast<int>(top));
    frame = ui.render(120, 30);
    const auto top_position = mouse_at(frame, std::to_string(top) + " c2s", 0);
    ui.escape("\x1b[A");
    frame = ui.render(120, 30);
    require(mouse_at(frame, std::to_string(top + 1) + " c2s", 0) == top_position,
        "Keyboard navigation above the viewport must reveal the preceding packet at the top row.");

    const auto scrollbar_x = pane_divider(frame).x - 1;
    const string thumb_glyph = ftxui::Terminal::GetQuirks().ComponentAscii() ? "#" : "┃";
    string thumb;
    const auto lines = screen_lines(frame);
    for (size_t row = 0; row < lines.size(); ++row) {
        const auto column = m1tmc::tui_character_at_column(lines[row], static_cast<size_t>(scrollbar_x));
        if (lines[row].substr(column, thumb_glyph.size()) == thumb_glyph) {
            thumb = pointer(0, scrollbar_x, static_cast<int>(row));
            break;
        }
    }
    require(!thumb.empty(), "The packet scrollbar must expose its visible thumb in the active terminal character mode.");
    string first_packet;
    for (uint64_t sequence = packet_count; sequence > 0; --sequence) {
        const auto candidate = std::to_string(sequence) + " c2s";
        if (contains(screen_lines(frame), " " + candidate)) {
            first_packet = mouse_at(frame, candidate, 0);
            break;
        }
    }
    require(!first_packet.empty(), "The packet viewport must contain a visible row for scrollbar interaction.");
    const auto track_click = thumb.substr(0, thumb.rfind(';') + 1) + first_packet.substr(first_packet.rfind(';') + 1);
    ui.mouse(track_click);
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "80 c2s") && contains(screen_lines(frame), "#" + std::to_string(top + 1) + " | c2s"),
        "Clicking the packet scrollbar must move the viewport without selecting a packet or resuming Follow Live.");

    ui.key(' ');
    ui.refresh();
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "#81 | c2s"), "Follow Live must return to the newest packet.");
}

void test_pane_scrolling_and_boundaries() {
    Fixture fixture;
    auto opaque = packet(2, 0);
    opaque.original.identifier = 32767;
    opaque.original.payload.assign(512, std::byte{0x41});
    fixture.history.record(opaque);
    auto ui = fixture.workspace();
    ui.refresh();
    auto frame = ui.render(80, 24);

    require(contains(screen_lines(frame), "#2 | c2s"), "The newest retained packet must initially be selected.");

    ui.mouse(mouse_at(frame, "Name:", 65));
    auto scrolled = ui.render(80, 24);

    require(scrolled != frame && !contains(screen_lines(scrolled), "Name:") && contains(screen_lines(scrolled), ">   2 c2s"),
        "Wheeling over details must scroll their text and preserve packet selection.");

    for (int step = 0; step < 40; ++step) {
        ui.key('}');
        scrolled = ui.render(80, 24);
    }
    ui.key('{');
    frame = ui.render(80, 24);

    require(frame != scrolled, "Scrolling back from the bottom must respond immediately without accumulated overscroll.");

    const auto wheel = mouse_at(frame, ">   2 c2s", 65);
    auto release = wheel;
    release.back() = 'm';
    ui.mouse(release);

    require(ui.render(80, 24) == frame, "Wheel releases must not move a selection.");

    ui.mouse(mouse_at(frame, "F1 Packets", 65));

    require(ui.render(80, 24) == frame, "Wheeling over navigation must not scroll a hidden pane.");

    ui.key('u');
    frame = ui.render(80, 24, 2);
    for (int step = 0; step < 20; ++step) {
        ui.key('}');
        frame = ui.render(80, 24, 2);
    }

    require(contains(screen_lines(frame), "ASCII (. = non-printable): AAAAAAAA"),
        "Every byte interpretation must remain reachable below an 80x24 terminal header.");

    ui.key('u');
    frame = ui.render(80, 24);
    click(ui, frame, "n New draft");
    frame = ui.render(80, 24);
    click(ui, frame, "s Send once");
    frame = ui.render(80, 24);
    ui.mouse(mouse_at(frame, "[original]", 65));

    require(fixture.sends == 0 && contains(screen_lines(ui.render(80, 24)), "SEND draft 1"),
        "Mouse scrolling during confirmation must not change or consume the send action.");
}

void test_script_mouse_caret() {
    FileDirectory directory;
    Fixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.refresh();
    ui.escape(keys[3]);
    ui.key('n');
    type(ui, "# café 狐😀\nwait 1\n");
    auto frame = ui.render(80, 24);
    const auto initial = ui.caret();

    require(initial.has_value(), "Script editing must expose a real terminal caret.");

    auto pressed = mouse_at(frame, "wait 1", 0);
    ui.mouse(mouse_at(frame, "wait 1", 4));
    ui.mouse(mouse_at(frame, "wait 1", 32));
    auto released = pressed;
    released.back() = 'm';
    ui.mouse(released);

    require(ui.caret() == initial, "Shift-selection, dragging and releases must not reposition the script caret.");

    ui.mouse(pressed);
    ui.render(80, 24);

    require(ui.caret() && ui.caret()->row + 1 == initial->row && ui.caret()->column == 0, "A script click must position the caret on the clicked code line.");

    ui.escape("\x1b[F");
    ui.key(8);
    ui.key('2');
    ui.key(19);
    frame = ui.render(80, 24);

    require(!ui.caret(), "Opening Save As must hide the code caret.");

    type(ui, "mouse-edited");
    ui.key('\r');

    require(!ui.caret() && contains(screen_lines(ui.render(80, 24)), "wait 2") && fixture.script_runs == 0,
        "Saving a mouse-positioned script edit must not run it.");

    std::ifstream saved(directory.root / "scripts/mouse-edited.m1t");
    const string contents{std::istreambuf_iterator<char>(saved), std::istreambuf_iterator<char>()};

    require(contents == "# café 狐😀\nwait 2\n", "The saved script must contain only the edited code.");

    ui.key('e');
    frame = ui.render(120, 40, 2);
    pressed = mouse_at("\n\n" + frame, "wait 2", 0);
    ui.mouse(pressed, 2);
    ui.render(120, 40, 2);

    require(ui.caret() && ui.caret()->column == 0, "Script clicks must account for the application header offset.");

    ui.render(40, 10);

    require(!ui.caret(), "An undersized terminal must invalidate the script caret.");

    ui.mouse(pressed, 2);
    ui.render(120, 40, 2);
    ui.key(5);
    ui.key('f');
    frame = ui.render(120, 40);

    require(!ui.caret() && contains(screen_lines(frame), "Saved scripts"), "A script file list must keep normal row selection and hide the edit caret.");

    click(ui, frame, "mouse-edited.m1t", 1);
    click(ui, frame, "mouse-edited.m1t", 1);

    require(contains(screen_lines(ui.render(120, 40)), "wait 2") && fixture.script_runs == 0 && fixture.sends == 0,
        "Double-click file opening must still work after script caret editing.");
}

void test_repeater_and_intercept_direct_controls() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[1]);
    auto frame = ui.render(120, 40);
    click(ui, frame, "n Draft selected packet");
    require(fixture.drafts.snapshot().size() == 1 && fixture.sends == 0, "The empty Repeater must create a local draft through its existing packet action.");
    frame = ui.render(120, 40);
    click(ui, frame, "Enter Fields");
    frame = ui.render(120, 40);
    click(ui, frame, "slotId = 0");
    frame = ui.render(120, 40);
    click(ui, frame, "Enter Edit value");
    ui.key(21);
    type(ui, "5");
    frame = ui.render(120, 40);
    click(ui, frame, "Enter Apply");
    require(fixture.drafts.find(1)->packet.payload[1] == byte{5} && fixture.sends == 0, "Mouse field selection must use the existing local editor and send nothing.");
    ui.key('c');
    frame = ui.render(120, 40);
    click(ui, frame, "slotId: 0 -> 5");
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Field: slotId") && contains(screen_lines(frame), "Payload offset 0"),
        "A changed field must open its mapped bytes in the existing inspector.");
    ui.key('f');
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Original and edited bytes"), "Entering Bytes from comparison must preserve the original/edited representation.");
    ui.key('e');
    ui.key(21);
    type(ui, "0006");
    ui.key('\r');
    require(fixture.drafts.find(1)->packet.payload[1] == byte{6} && fixture.sends == 0, "The existing byte editor must update the same local draft without sending.");
    ui.key(27);
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "[F2 Repeater]") && contains(screen_lines(frame), "slotId: 0 -> 6"),
        "Esc from draft Bytes must restore the selected draft and its refreshed comparison without waiting for a timer tick.");
    ui.key('E');
    ui.key('u');
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Field: slotId"), "Keyboard field selection must open the same mapped bytes.");
    ui.key(27);
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Packet fields") && contains(screen_lines(frame), "Enter Edit value"),
        "Leaving mapped Bytes must restore the field-selection context.");
    ui.key(27);
    ui.escape(keys[2]);
    frame = ui.render(80, 24);
    click(ui, frame, "R Settings");
    frame = ui.render(80, 24);
    click(ui, frame, "Packet ID   ");
    ui.key(21);
    type(ui, "0x34");
    frame = ui.render(80, 24);
    click(ui, frame, "Enter Save setting");
    require(fixture.interception_commands == 0, "Structured mouse configuration must remain local until the explicit Arm action.");
    ui.key(27);
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
    fixture.intercept.remaining_ms = 30000;
    ui.refresh();
    frame = ui.render(120, 40);
    click(ui, frame, "u Bytes");
    ui.render(120, 40);
    ui.key(27);
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "[F3 Intercept]") && contains(screen_lines(frame), "Held sequence 42") && fixture.interception_commands == 0,
        "Esc from held Bytes must preserve the interception decision without resolving or leaving it.");
}

void test_interception_browser_mouse_selection() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[2]);
    for (const size_t width : {80, 120, 160}) {
        const auto frame = ui.render(width, 24);
        require(contains(screen_lines(frame), "Known packet types") && contains(screen_lines(frame), "Hold until released"),
            "The browser and prepared timeout must remain visible at minimum terminal height.");
    }
    ui.render(120, 40);
    ui.navigate(12);
    auto frame = ui.render(120, 40);
    vector<string> labels;
    for (const auto& line : screen_lines(frame)) {
        auto first = line.find("Play c2s ");
        if (first == string::npos) {
            first = line.find("Play s2c ");
        }
        if (first != string::npos) {
            labels.push_back(line.substr(first, line.find(' ', first + 9) - first));
        }
    }
    require(labels.size() > 3, "The interception browser fixture must expose several packet rows.");
    const auto label = labels[labels.size() / 2];
    const auto position = mouse_at(frame, label, 0);
    ui.mouse(position);
    frame = ui.render(120, 40);
    require(mouse_at(frame, label, 0) == position && fixture.interception_commands == 0,
        "Clicking a visible catalog row must keep the viewport stationary and send no interception command.");
    ui.escape("\x1b[B");
    frame = ui.render(120, 40);
    require(fixture.interception_commands == 0 && contains(screen_lines(frame), "Prepared target:"),
        "Keyboard browsing must prepare another target without arming.");
    click(ui, frame, "/ Search");
    type(ui, "keep_alive");
    ui.key('\r');
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "keep_alive") && fixture.interception_commands == 0,
        "Mouse-opened catalog search must remain local.");
    click(ui, frame, "Enter Review rule");
    frame = ui.render(120, 40);
    require(fixture.interception_commands == 0, "The visible Arm action must first review the selected rule.");
    click(ui, frame, "Enter Arm once");
    require(fixture.interception_commands == 1 && fixture.intercept.armed, "Confirming the visible Arm action must invoke the existing control layer once.");
}

void test_held_field_mouse_selection() {
    Fixture fixture;
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x1d, vector<byte>(25)}, false};
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[2]);
    auto frame = ui.render(120, 40);
    ui.navigate(4);
    frame = ui.render(120, 40);
    const auto toolbar_position = mouse_at(frame, "f Forward unchanged", 0);
    const auto position = mouse_at(frame, "y = 0", 0);
    ui.mouse(position);
    frame = ui.render(120, 40);
    require(mouse_at(frame, "y = 0", 0) == position && contains(screen_lines(frame), "Field: y") && fixture.interception_commands == 0,
        "Mouse field selection must preserve the viewport, update context and issue no control command.");
    require(mouse_at(frame, "f Forward unchanged", 0) == toolbar_position, "Changing the selected field must keep the action toolbar anchored.");
    ui.key('\r');
    frame = ui.render(80, 24);
    require(contains(screen_lines(frame), "Set y = 0") && fixture.interception_commands == 0,
        "Enter must open a prefilled value editor that remains usable at minimum width.");
    ui.key(27);
    ui.escape("\x1b[B");
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Field: z"), "Keyboard navigation must select the neighboring decoded field.");
}

void test_held_packet_action_strip() {
    for (const size_t width : {80, 120, 160}) {
        Fixture fixture;
        fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
        auto ui = fixture.workspace();
        ui.refresh();
        ui.escape(keys[2]);
        auto frame = ui.render(width, 24);
        require(frame.find("Held original packet") < frame.find("f Forward") && frame.find("d Drop") < frame.find("Shift+Tab actions"),
            "Held actions must appear below packet content and above the shortcut footer.");
        click(ui, frame, "f Forward");
        frame = ui.render(width, 24);
        require(contains(screen_lines(frame), "Enter: FORWARD ORIGINAL") && fixture.interception_commands == 0,
            "Mouse Forward must open the existing explicit confirmation and send nothing.");
        require(!contains(screen_lines(frame), "d Drop") && fixture.interception_commands == 0,
            "Release controls must be replaced by confirmation actions while a decision is pending.");
        ui.key(27);
        frame = ui.render(width, 24);
        click(ui, frame, "e Edit hex");
        frame = ui.render(width, 24);
        require(contains(screen_lines(frame), "OVERWRITE") && ui.caret().has_value() && !contains(screen_lines(frame), "Hex:") && fixture.interception_commands == 0,
            "Mouse Edit must open the shared grid editor without releasing traffic.");
        ui.key(27);
        ui.key('u');
        frame = ui.render(width, 24);
        click(ui, frame, "d Drop");
        fixture.intercept.held.reset();
        ui.refresh();
        ui.key('\r');
        frame = ui.render(width, 24);
        require(fixture.interception_commands == 0 && !contains(screen_lines(frame), "f Forward"),
            "Expiry must remove held decisions and invalidate their pending confirmation.");
        fixture.intercept.held = PacketHistoryEntry{43, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
        ui.refresh();
        frame = ui.render(width, 24);
        click(ui, frame, "d Drop");
        frame = ui.render(width, 24);
        click(ui, frame, "Enter Confirm");
        require(fixture.interception_commands == 1 && !fixture.intercept.held, "Only explicit confirmation may dispatch the held decision.");
    }
}

void test_interception_toolbar_focus() {
    Fixture fixture;
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[2]);
    auto frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "[f Forward unchanged]") && contains(screen_lines(frame), "[r Reset]"),
        "Primary release and disabled Reset must appear as recognizable compact controls.");
    const auto before = frame;
    ui.mouse(mouse_at(frame, "e Edit hex", 35));
    frame = ui.render(120, 30);
    require(frame != before && fixture.interception_commands == 0, "Toolbar hover must provide visual feedback without activating an action.");
    ui.escape("\x1b[Z");
    ui.render(120, 30);
    ui.escape("\x1b[C");
    ui.render(120, 30);
    ui.key(27);
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "slotId = 7") && fixture.intercept.held, "Leaving toolbar focus must retain the held packet and field editor.");
    ui.key('\r');
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Set slotId = 7"), "Enter outside toolbar focus must continue to edit the selected field.");
    ui.key(27);
    fixture.intercept.edited = m1tmc::MinecraftPacket{0x34, {byte{0}, byte{5}}};
    ++fixture.intercept.edit_revision;
    ui.refresh();
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "[f Forward edited]"), "Local modifications must give Forward contextual wording.");
    click(ui, frame, "f Forward edited");
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "FORWARD EDITED") && fixture.interception_commands == 0, "Edited Forward must retain its explicit confirmation.");
    ui.key(27);
    ui.render(120, 30);
    ui.escape("\x1b[Z");
    ui.render(120, 30);
    ui.key('\t');
    ui.render(120, 30);
    ui.key('\r');
    require(fixture.interception_commands == 0 && fixture.intercept.held && contains(screen_lines(ui.render(120, 30)), "FORWARD EDITED"),
        "Keyboard toolbar activation must open the existing release confirmation without sending.");
}

void test_entity_row_selection() {
    Fixture fixture;
    auto ui = fixture.workspace();
    m1tmc::EntitySnapshot snapshot;
    snapshot.enabled = true;
    for (const auto& name : {"zombie", "fox"}) {
        m1tmc::EntityRecord entity;
        entity.id = static_cast<int>(snapshot.entries.size()) + 1;
        entity.generation = entity.id;
        entity.state = m1tmc::EntityState::Spawned;
        entity.type_name = name;
        snapshot.entries.push_back(entity);
    }
    snapshot.matches = snapshot.entries.size();
    m1tmc::EntityWorkspaceAccess access;
    access.snapshot = [&snapshot](auto, auto, auto) {
        return snapshot;
    };
    ui.set_entities(std::move(access));
    ui.refresh();
    ui.escape(keys[4]);
    auto frame = ui.render(120, 40);
    click(ui, frame, "i ID");
    frame = ui.render(120, 40);
    click(ui, frame, "Fox");
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Type: Fox") && !contains(screen_lines(frame), "paused snapshot"),
        "Clicking a visible entity must update its overview while observation remains live.");
    snapshot.entries[1].last_sequence = 100;
    snapshot.entries[1].name = "Nearby Fox";
    ui.refresh();
    frame = ui.render(120, 40);
    require(contains(screen_lines(frame), "Name: Nearby Fox") && !contains(screen_lines(frame), "paused snapshot"),
        "Mouse selection must retain the same lifetime and receive live identity updates when sorting changes its row.");
    snapshot.entries[1].last_sequence = 0;
    ui.refresh();
    ui.render(120, 40);
    ui.key('\r');
    require(contains(screen_lines(ui.render(120, 40)), "Entity events"), "Enter must open the selected entity timeline.");
    ui.key(27);
    require(contains(screen_lines(ui.render(120, 40)), "Type: Fox"), "Esc must return from a timeline to the same selected entity.");
    ui.escape("\x1b[A");
    require(contains(screen_lines(ui.render(120, 40)), "Type: Zombie"), "Keyboard navigation must preserve the same entity selection model.");
}

void test_packet_byte_mouse_navigation() {
    Fixture fixture;
    fixture.history.record(packet(2, 5));
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('u');
    auto frame = ui.render(120, 40, 2);
    const auto byte_click = mouse_at("\n\n" + frame, "05]", 0);
    ui.mouse(byte_click, 2);
    frame = ui.render(120, 40, 2);

    require(contains(screen_lines(frame), "Payload offset 1") && contains(screen_lines(frame), "selected 1/1"),
        "Mouse byte selection must account for the application header and select the clicked payload byte.");

    fixture.history.record(packet(3, 9));
    ui.refresh();
    ui.key(m1tmc::TERMINAL_KEY_ESCAPE);
    frame = ui.render(120, 40);

    require(contains(screen_lines(frame), "#2 | c2s") && contains(screen_lines(frame), "View paused"),
        "Leaving byte inspection must preserve the selected occurrence and paused packet context while traffic continues.");
    ui.key(' ');
    ui.refresh();

    require(contains(screen_lines(ui.render(120, 40)), "#3 | c2s") && fixture.sends == 0 && fixture.drafts.snapshot().empty(),
        "Following live traffic must resume explicitly after byte inspection without creating or sending data.");
}

void test_document_mouse_caret() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('n');
    ui.key('J');
    auto frame = ui.render(80, 24);

    require(ui.caret().has_value(), "Opening packet JSON must expose a terminal caret.");

    const auto initial = *ui.caret();
    const auto lines = screen_lines(frame);
    size_t row = 0;
    size_t column = 0;
    for (; row < lines.size(); ++row) {
        const auto field = lines[row].find("\"slotId\": 0");
        if (field != string::npos) {
            column = field + string("\"slotId\": ").size();
            break;
        }
    }

    require(row < lines.size(), "The JSON value must be visible for mouse editing.");

    const string position = ';' + std::to_string(column + 1) + ';' + std::to_string(row + 1);
    ui.mouse("\x1b[<4" + position + 'M');
    ui.render(80, 24);

    require(ui.caret() == initial, "Shift-click must preserve terminal selection instead of moving the editor caret.");

    ui.mouse("\x1b[<32" + position + 'M');
    ui.mouse("\x1b[<0" + position + 'm');

    require(ui.caret() == initial, "Mouse movement and releases must not move the caret.");

    ui.mouse("\x1b[<0" + position + 'M');
    ui.render(80, 24);

    require(ui.caret() == m1tmc::TuiTextCursor{row, column}, "A plain left click must move the caret to the displayed JSON character.");

    ui.escape("\x1b[3~");
    ui.key('5');
    ui.key(19);
    ui.render(80, 24);

    require(!ui.caret() && fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0,
        "Applying a mouse-positioned edit must update the draft, hide the caret, and send nothing.");

    ui.key('J');
    frame = ui.render(120, 40, 2);
    const auto before = ui.caret();
    const auto click = mouse_at("\n\n" + frame, "\"slotId\": 5", 0);
    ui.mouse(click, 2);
    ui.render(120, 40, 2);

    require(ui.caret() && ui.caret()->row != before->row, "Editor clicks below the application header must account for its row offset.");

    ui.render(40, 10);

    require(!ui.caret(), "An undersized terminal must invalidate the editor caret and click areas.");

    ui.mouse(click, 2);
    ui.render(120, 40, 2);

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0,
        "Old click areas after resizing must not modify or send a packet.");
}

void test_packet_context_transfers() {
    for (const std::size_t width : {80, 120, 160}) {
        Fixture fixture;
        fixture.history.record(packet(2, 2));
        fixture.history.record(packet(3, 3));
        auto ui = fixture.workspace();
        ui.refresh();
        auto frame = ui.render(width, 30);
        const auto position = mouse_at(frame, "3 c2s", 0);
        ui.mouse(mouse_at(frame, "2 c2s", 2));
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "Send to Repeater") && mouse_at(frame, "3 c2s", 0) == position,
            "Right-click must select the actual packet and preserve its viewport position.");
        click(ui, frame, "Send to Repeater");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[F2 Repeater]") && fixture.drafts.snapshot().size() == 1 && fixture.sends == 0,
            "Context transfer must navigate to an unsent Repeater draft.");
        const auto draft = fixture.drafts.find(1);
        require(draft && draft->source_sequence == 2 && draft->packet.payload == vector<byte>{byte{0}, byte{2}} &&
                draft->context.direction == PacketDirection::ClientToServer && draft->context.protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8,
            "Draft transfer must preserve the clicked packet's bytes and protocol identity.");
        require(fixture.drafts.edit(1, {byte{0}, byte{5}}).has_value(), "The draft must support an existing local edit before opening Actions.");
        ui.refresh();
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[Fields]"), "Repeater Actions must expose existing item editing operations.");
        require(fixture.drafts.edit(1, {byte{0}, byte{6}}).has_value(), "A same-size concurrent draft edit must be representable.");
        ui.refresh();
        frame = ui.render(width, 30);
        require(!contains(screen_lines(frame), "[Fields]") && fixture.sends == 0, "Changing packet bytes must close Actions even when the draft row size remains unchanged.");
        ui.escape(keys[0]);
        frame = ui.render(width, 30);
        ui.mouse(mouse_at(frame, "1 c2s", 2));
        frame = ui.render(width, 30);
        click(ui, frame, "Intercept this type");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[F3 Intercept]") && contains(screen_lines(frame), "Prepared target: c2s 0x34") && fixture.interception_commands == 0,
            "Intercept transfer must prepare the clicked type without arming.");
        ui.escape(keys[0]);
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        click(ui, frame, "[Pin]");
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[Unpin]"), "Pin Actions must reflect the selected packet's current pin state.");
        click(ui, frame, "[Unpin]");
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "Copy packet details"), "Shift+F10 must expose the same Actions without right-click support.");
        click(ui, frame, "Copy packet details");
        frame = ui.render(width, 30);
        require(frame.contains("\x1b]52;c;") && frame.contains("\x07") && contains(screen_lines(frame), "terminal support required"),
            "Copy must issue a bounded OSC 52 request and report its terminal dependency honestly.");
        require(!ui.render(width, 30).contains("\x1b]52;c;"), "A clipboard request must be emitted only once.");
        ui.escape("\x1b[21;2~");
        ui.render(width, 30);
        fixture.sessions.back().protocol_generation++;
        ui.refresh();
        frame = ui.render(width, 30);
        require(!contains(screen_lines(frame), "Send to Repeater"), "A protocol-generation change must invalidate a packet context menu.");
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        ui.key(27);
        require(!contains(screen_lines(ui.render(width, 30)), "Send to Repeater"), "Esc must dismiss Actions without leaving the packet list.");
        ui.escape("\x1b[21;2~");
        ui.render(width, 30);
        fixture.sessions.clear();
        ui.refresh();
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        require(!contains(screen_lines(frame), "Send to Repeater") && fixture.sends == 0 && fixture.interception_commands == 0,
            "Unavailable sessions must not expose executable packet transfers.");
    }
}

void test_grid_restore_after_rejected_paste() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('n');
    ui.key('e');
    const string oversized_paste(512 * 1024, '0');
    for (const unsigned char character : oversized_paste) {
        ui.paste(character);
    }
    ui.finish_paste();
    require(contains(screen_lines(ui.render(120, 30)), "paste is too large"), "Oversized paste must be rejected without applying its prefix.");
    ui.key(m1tmc::TERMINAL_KEY_RELOAD);
    for (const unsigned char character : string("0005")) {
        ui.paste(character);
    }
    ui.finish_paste();
    require(!contains(screen_lines(ui.render(120, 30)), "paste is too large"), "Restore must clear obsolete overflow state before accepting another paste.");
    ui.key(m1tmc::TERMINAL_KEY_SAVE);
    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0,
        "A valid paste after Restore must apply locally through the existing draft path and send nothing.");
}

void test_repeater_grid_paste() {
    Fixture fixture;
    auto ui = fixture.workspace();
    ui.refresh();
    ui.key('n');
    ui.key('e');
    auto frame = ui.render(80, 24);
    require(ui.caret().has_value() && contains(screen_lines(frame), "OVERWRITE"), "Repeater Hex must enter the grid editor directly.");
    ui.escape("\x1b[C");
    ui.escape("\x1b[C");
    ui.paste('0');
    ui.paste('5');
    ui.finish_paste();
    frame = ui.render(80, 24);
    require(contains(screen_lines(frame), "05") && fixture.drafts.find(1)->packet.payload.back() == byte{0},
        "Completing bracketed paste must update the working grid without applying or sending.");
    ui.key(19);
    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0,
        "Grid Apply must use the draft control path and preserve unrelated bytes.");
    ui.key('u');
    require(contains(screen_lines(ui.render(80, 24)), "[edited]"), "Back must restore the selected edited draft.");
}

void test_shared_workspace_interactions() {
    for (const std::size_t width : {80, 120, 160}) {
        Fixture fixture;
        auto ui = fixture.workspace();
        ui.refresh();
        auto frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[Shift+F10 Actions]") && !contains(screen_lines(frame), "Ctrl+A"),
            "Actions must be a visible control with an editing-safe keyboard alternative.");
        ui.key(1);
        require(!contains(screen_lines(ui.render(width, 30)), "Copy packet details"), "Ctrl+A must not open item Actions.");
        click(ui, frame, "1 c2s");
        frame = ui.render(width, 30);
        ui.mouse(mouse_at(frame, "1 c2s", 0));
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "Payload offset"), "Double-clicking a packet must open its existing byte inspector without sending.");
        ui.key(27);
        ui.key('n');
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "[Enter Fields]") && !contains(screen_lines(frame), "[E Fields]"),
            "Repeater must expose one primary field action while retaining its legacy shortcut.");
        ui.escape("\x1b[Z");
        ui.render(width, 30);
        ui.key('\r');
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "Packet fields"), "Keyboard toolbar activation must open draft fields without sending.");
        ui.key('\r');
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        require(contains(screen_lines(frame), "Set slotId") && !contains(screen_lines(frame), "[Edit value]"),
            "Actions must not interrupt a field editor or replace its input context.");
        ui.key(27);
        ui.render(width, 30);
        require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0,
            "Selection, inspection, field preparation and cancellation must perform no network operation.");
        for (const auto key : keys) {
            ui.escape(key);
            frame = ui.render(width, 30);
            assert_layout(screen_lines(frame), 30, width);
            require(contains(screen_lines(frame), "Shift+Tab actions"), "Every workspace must expose keyboard access to its action toolbar.");
            ui.escape("\x1b[Z");
            ui.render(width, 30);
            ui.key(27);
        }
    }
}

void test_field_actions_override_toolbar_focus() {
    Fixture fixture;
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};
    auto ui = fixture.workspace();
    ui.refresh();
    ui.escape(keys[2]);
    ui.render(120, 30);
    ui.escape("\x1b[Z");
    ui.key('\t');
    ui.render(120, 30);
    ui.escape("\x1b[21;2~");
    auto frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "[Edit value]"), "Held field Actions must offer the selected field's editor.");
    ui.key('\r');
    frame = ui.render(120, 30);
    require(contains(screen_lines(frame), "Set slotId = 7") && fixture.interception_commands == 0,
        "A menu's Enter action must edit the clicked field even when Forward previously had toolbar focus.");
}

}

int main() {
    return m1tmc::test::run([&] {
        test_repeater_grid_paste();
        test_grid_restore_after_rejected_paste();
        test_shared_workspace_interactions();
        test_packet_context_transfers();
        test_field_actions_override_toolbar_focus();
        test_navigation_and_help();
        test_help_and_shell_suspension();
        test_packet_navigation_preserves_csi_and_ss3_key_sequences();
        test_remaining_workspace_layouts();
        test_mouse_navigation_and_actions();
        test_packet_filter_controls_and_pins();
        test_packet_subsections();
        test_packet_catalog_workflow();
        test_pane_dragging_and_preferences();
        test_byte_divider_preferences();
        test_packet_and_repeater_responsive_layout();
        test_file_mouse_opening();
        test_scrolled_file_mouse_opening();
        test_campaign_file_mouse_opening();
        test_packet_experiment_journey();
        test_nested_byte_navigation();
        test_operational_navigation();
        test_small_terminal_and_row_selection();
        const auto previous_quirks = ftxui::Terminal::GetQuirks();
        for (const bool ascii : {false, true}) {
            auto quirks = previous_quirks;
            quirks.SetComponentAscii(ascii);
            ftxui::Terminal::SetQuirks(quirks);
            test_packet_list_viewport();
        }
        ftxui::Terminal::SetQuirks(previous_quirks);
        test_pane_scrolling_and_boundaries();
        test_entity_row_selection();
        test_packet_byte_mouse_navigation();
        test_repeater_and_intercept_direct_controls();
        test_interception_browser_mouse_selection();
        test_held_field_mouse_selection();
        test_held_packet_action_strip();
        test_interception_toolbar_focus();
        test_document_mouse_caret();
        test_script_mouse_caret();
        test_filter_cancellation();
        test_editor_and_send_cancellation();
        test_interception_cancellation();
        test_script_buffer_and_resize();
        test_listener_reset_preserves_local_work();
        test_listener_reset_cancels_packet_actions();
        return 0;
    });
}
