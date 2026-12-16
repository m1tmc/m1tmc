// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiNavigationTestSupport.hpp"

#include <ftxui/screen/terminal.hpp>
#include <iostream>

namespace m1tmc::test::navigation {

void test_navigation_and_help() {
    WorkspaceFixture fixture;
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

        require(contains_line(screen, '[' + string(labels[index]) + ']'), "A workspace switch must show exactly the selected page.");

        ui.key('?');

        auto help = screen_lines(ui.render(80, 24));

        require(contains_line(help, "Help | current workspace"), "Help must be available in every workspace.");

        if (index == 1) {
            require(contains_line(help, "s then Enter"), "Repeater help must explain explicit sending.");
        }
        if (index == 5) {
            require(contains_line(help, "No probes are sent"), "Server help must state its passive behavior.");
        }
        if (index == 0) {
            ui.key('3');
            ui.navigate(1000);
            help = screen_lines(ui.render(80, 24));
            assert_layout(help, 24, 80);

            require(contains_line(help, "Ctrl+C or Ctrl+D exits") && contains_line(help, "F12 stops the connection"), "Help must distinguish exiting from stopping the proxy.");
            require(contains_line(help, "q stops and returns Home") && contains_line(help, "q exits"), "Help must explain both workbench quit contexts.");
        }

        ui.key('?');

        require(!contains_line(screen_lines(ui.render(80, 24)), "Help | current workspace"), "Closing help must restore its source page.");

        ui.back();

        require(contains_line(screen_lines(ui.render(80, 24)), "[F1 Packets]"), "Esc must return each workspace to packets.");
    }

    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Navigation and help must never perform network actions."
    );

    for (const auto sequence : {"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~"}) {
        ui.escape(sequence);
    }

    require(contains_line(screen_lines(ui.render(80, 24)), "[F4 Entities]"), "CSI forms of F1-F4 must also navigate.");

    ui.back();
    ui.key('b');
    ui.key('B');

    require(contains_line(screen_lines(ui.render(80, 24)), "Pinned packets |"), "The bookmark snapshot must remain accessible.");

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "Packets |"), "Esc must leave bookmarks for the packet list.");

    ui.escape(keys[7]);
    ui.key('\t');

    require(contains_line(screen_lines(ui.render(80, 24)), "Connection 1 of 2"), "Tab on Status must update the selected connection without exposing its internal ID.");
    require(ui.key('q'), "q must quit outside an editor.");
}

void test_help_and_shell_suspension() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.render(120, 30);

    const auto selected = ui.selected_session();
    ui.key('?');

    auto frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Essentials") && contains_line(screen_lines(frame), "3 Reference"), "Help must begin with a compact overview and visible access to advanced reference.");

    ui.escape("\x1b[Z");
    ui.key('\r');

    require(!contains_line(screen_lines(ui.render(120, 30)), "Help | current workspace"), "Help actions must support the same keyboard focus and activation as workspace actions.");

    ui.key('?');
    ui.render(120, 30);
    ui.key('\t');
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "[2 Workflow]") && ui.selected_session() == selected, "Tab in Help must navigate help sections without changing the selected Minecraft session.");
    require(!ui.key('q') && !contains_line(screen_lines(ui.render(120, 30)), "Help | current workspace"), "Quit within Help must dismiss Help and preserve the workspace.");

    ui.escape("\x1b[21;2~");

    require(contains_line(screen_lines(ui.render(120, 30)), "Send to Repeater"), "The fixture must expose packet Actions.");

    ui.suspend();

    require(!contains_line(screen_lines(ui.render(120, 30)), "Send to Repeater") && ui.selected_session() == selected, "Leaving Workbench for Home or Settings must discard transient menus and retain session selection.");

    ui.escape("\x1b[21;2~");
    ui.render(120, 30);

    require(!contains_line(screen_lines(ui.render(80, 24)), "Send to Repeater"), "Resizing must dismiss old menu geometry and click targets.");
    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Help and shell transitions must not execute live operations."
    );
}

void test_mouse_navigation_and_actions() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();

    const auto initial = ui.render(120, 30);
    ui.mouse(mouse_at(initial, "F2 Repeater", 35));

    const auto hovered = ui.render(120, 30);

    require(hovered != initial && contains_line(screen_lines(hovered), "[F1 Packets]"), "Hover must highlight a workspace tab without changing pages.");
    require(fixture.sends == 0 && fixture.drafts.snapshot().empty(), "Hover must never create drafts or send packets.");

    click(ui, hovered, "F2 Repeater");

    const auto empty_repeater = ui.render(120, 30);

    require(contains_line(screen_lines(empty_repeater), "[F2 Repeater]"), "Mouse clicks must open the corresponding workspace.");

    require(!contains_line(screen_lines(empty_repeater), "s Send custom packet"), "An empty Repeater must not offer an unusable send action.");

    ui.key('s');

    require(fixture.sends == 0, "A disabled send button must not act when there is no draft.");

    click(ui, ui.render(120, 30), "F1 Packets");
    click(ui, ui.render(120, 30), "n New draft");

    require(fixture.drafts.snapshot().size() == 1 && fixture.sends == 0, "The Draft button must create a local draft without sending.");

    click(ui, ui.render(120, 30), "e Hex");

    const auto editing = ui.render(120, 30);
    click(ui, editing, "F3 Intercept");

    const auto blocked = screen_lines(ui.render(120, 30));

    require(contains_line(blocked, "[F2 Repeater]") && contains_line(blocked, "Finish the edit"), "Mouse navigation must preserve unfinished edits and explain why the switch was blocked.");

    click(ui, ui.render(120, 30), "Esc Cancel");
    click(ui, ui.render(120, 30), "u Back");
    click(ui, ui.render(120, 30), "s Send custom packet");

    auto confirmation = ui.render(120, 30);

    require(contains_line(screen_lines(confirmation), "SEND draft 1") && fixture.sends == 0, "The Send button must open the existing confirmation without transmitting.");

    ui.mouse(mouse_at(confirmation, "Enter Send custom packet", 32));

    require(fixture.sends == 0, "Dragging over a confirmation button must not transmit.");

    click(ui, confirmation, "Enter Send custom packet");

    require(fixture.sends == 1 && fixture.last_send_session == fixture.sessions.back().number, "Confirming by mouse must send exactly once to the selected session.");

    ui.mouse(mouse_at(confirmation, "Enter Send custom packet", 0));

    require(fixture.sends == 1, "An additional press before redraw must not reuse a consumed send confirmation.");

    const auto valid = ui.render(120, 30);
    ui.render(40, 10);
    click(ui, valid, "s Send custom packet");

    require(fixture.sends == 1, "A resize fallback must invalidate old button hit boxes.");
}

void test_operational_navigation() {
    WorkspaceFixture fixture;
    fixture.status_lines = {
        {"Connection status: listening | 127.0.0.1:25566"},
        {"Capture: FAILED", false, true},
        {"File: capture.jsonl", true},
        {"Records: 10 | filtered events: 0", true},
        {"Output events dropped: 3 | sink failures: 1"}
    };

    auto ui = fixture.workspace();

    ui.refresh();
    ui.escape(keys[7]);

    auto frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Inspection: encrypted Play ready") && !contains_line(screen_lines(frame), "Packet retention and display"), "Status must separate usable encrypted inspection from optional retention diagnostics.");
    require(
        contains_line(screen_lines(frame), "Connection status: listening") &&
        contains_line(screen_lines(frame), "Capture: FAILED") &&
        contains_line(screen_lines(frame), "Output events dropped: 3") &&
        !contains_line(screen_lines(frame), "Records: 10"),
        "Operational failures must stay visible in the summary while detailed capture counters remain available through diagnostics."
    );

    ui.mouse(mouse_at(frame, "d Diagnostics", 0));

    require(contains_line(screen_lines(ui.render(120, 30)), "Technical details"), "The Status diagnostics action must reveal the existing detailed state.");

    ui.navigate(10);

    require(contains_line(screen_lines(ui.render(120, 30)), "Packet retention and display"), "Status details must keep retention information reachable by scrolling.");

    ui.key('d');
    fixture.sessions.back().inspecting = false;
    fixture.sessions.back().ready = false;
    ui.refresh();
    frame = ui.render(120, 30);

    require(
        contains_line(screen_lines(frame), "Encryption: enabled") &&
        contains_line(screen_lines(frame), "Inspection: relay only") &&
        contains_line(screen_lines(frame), "Packet sending: unavailable"),
        "Encrypted relay traffic must not appear inspectable or injection-ready."
    );

    fixture.sessions.clear();
    fixture.status_lines = {{"Connection status: stopped"}, {"Proxy error: Address already in use.", false, true}, {"Capture: off"}};
    ui.refresh();

    require(contains_line(screen_lines(ui.render(120, 30)), "Proxy error: Address already in use.") && contains_line(screen_lines(ui.render(120, 30)), "No active"), "Status must not retain the disconnected session's inspection readiness.");

    std::ostream output(&fixture.log);
    output << "[ERROR] Selected failure\n[INFO] Most recent line\n";
    ui.escape(keys[6]);
    frame = ui.render(120, 30);
    ui.mouse(mouse_at(frame, "[ERROR] Selected failure", 0));
    output << "[INFO] A later event\n";
    ui.refresh();
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "paused view") && !contains_line(screen_lines(frame), "A later event"), "Clicking an older log row must freeze inspection while logging continues.");

    ui.mouse(mouse_at(frame, "Space Resume live", 0));

    require(contains_line(screen_lines(ui.render(120, 30)), "A later event"), "The log action must restore live following.");

    output << string(480, 'x') << " DETAIL END" << '\n';
    ui.refresh();
    ui.render(80, 24);
    ui.key(']');
    ui.key(']');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "paused view") && contains_line(screen_lines(frame), "DETAIL END"), "Detail scrolling must expose the end of a long output line and freeze live inspection.");

    ui.key(' ');
    ui.key('2');
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "[ERROR] Selected failure") && !contains_line(screen_lines(frame), "[INFO] Most recent line"), "The Logs severity control must show operational issues without routine output.");

    ui.mouse(mouse_at(frame, "/ Filter", 0));

    for (const char character : string("SELECTED")) {
        ui.key(character);
    }

    ui.key('\r');
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Filter: SELECTED") && contains_line(screen_lines(frame), "[ERROR] Selected failure"), "Mouse-opened log search must filter case-insensitively without changing verbosity.");

    ui.escape("\x1b[21;2~");
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Copy message"), "Log inspection must expose copying through keyboard Actions.");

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
    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Operational navigation and diagnostics must never send packets or run scripts."
    );
}

void test_filter_cancellation() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('f');
    type_keys(ui, "0xnope");
    ui.key('\r');

    require(contains_line(screen_lines(ui.render(80, 24)), "Invalid packet ID"), "Invalid filters must keep a correctable error visible.");

    ui.escape(keys[1]);

    require(contains_line(screen_lines(ui.render(80, 24)), "[F1 Packets]") && contains_line(screen_lines(ui.render(80, 24)), "Finish the edit"), "Workspace switches must not silently discard an active filter.");

    ui.key(21);
    type_keys(ui, "0x34");
    ui.key('\r');
    ui.refresh();

    require(contains_line(screen_lines(ui.render(80, 24)), "ID 0x34"), "Corrected filter input must apply normally.");

    ui.key('/');

    m1tmc::test::paste_text(ui, string("q?\n"));

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "held_item_slot") && fixture.sends == 0, "Cancelled paste must neither change the filter nor trigger shortcut actions.");

    ui.escape(keys[6]);

    require(contains_line(screen_lines(ui.render(80, 24)), "Log controls: ?[31m"), "Log controls must be displayed as text, not executed.");

    ui.back();
    ui.key('o');

    require(contains_line(screen_lines(ui.render(80, 24)), "received traffic"), "The current source filter must be visible.");
}

void test_editor_and_send_cancellation() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('n');

    require(fixture.drafts.snapshot().size() == 1 && contains_line(screen_lines(ui.render(80, 24)), "[F2 Repeater]"), "Creating a draft must open Repeater without sending.");

    ui.key('e');
    ui.key(21);
    type_keys(ui, "0005");
    ui.escape(keys[0]);

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0}, "Switching during a hex edit must not apply it.");

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "[F2 Repeater]"), "The first Esc must cancel editing and leave the draft visible.");

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "Local drafts"), "The second Esc must return from bytes to the selected draft.");

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "[F1 Packets]"), "Esc from drafts must return to packets.");

    ui.escape(keys[1]);
    ui.key('s');
    ui.escape(keys[0]);

    require(fixture.sends == 0 && contains_line(screen_lines(ui.render(80, 24)), "SEND draft 1"), "A function key must not confirm or discard a pending send.");

    ui.back();
    ui.key('\r');

    require(fixture.sends == 0, "Enter after cancelled confirmation must not send.");

    ui.key('u');
    ui.key('e');
    ui.key(21);
    type_keys(ui, "0005");
    ui.back();

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0} && contains_line(screen_lines(ui.render(80, 24)), "Bytes |"), "Byte-editor cancellation must preserve the draft and inspector.");

    ui.back();
    ui.back();
    ui.escape(keys[1]);
    ui.key('J');

    require(contains_line(screen_lines(ui.render(80, 24)), "Document editor"), "Complete packet JSON must remain accessible.");
    require(!ui.key('q'), "q must be document text while editing, not a quit command.");

    ui.back();

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0}, "Cancelling a document must leave the draft untouched.");

    ui.key('s');
    ui.key('\r');

    require(fixture.sends == 1 && fixture.last_send_session == 2, "Only an explicit confirmation may send, in the selected session.");
}

void test_interception_cancellation() {
    WorkspaceFixture fixture;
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

    require(fixture.interception_commands == 1 && contains_line(screen_lines(ui.render(80, 24)), "Enter: FORWARD"), "Switching while a release is pending must neither forward nor disable it.");

    ui.back();
    ui.key('\r');

    require(fixture.interception_commands == 1, "Cancelled held-packet confirmation must not release anything.");

    ui.back();
    ui.back();

    require(fixture.intercept.held && contains_line(screen_lines(ui.render(80, 24)), "HELD #77"), "Leaving Intercept must keep the hold and show its status on the packet screen.");

    fixture.intercept.held->sequence = 12345678901234567890ULL;
    ui.refresh();

    require(contains_line(screen_lines(ui.render(80, 24)), "HELD #12345678901234567890 | 10000 ms"), "The held sequence and timeout must remain visible on a narrow terminal.");

    ui.escape(keys[2]);
    ui.key('d');
    ui.key('\r');

    require(fixture.interception_commands == 2 && !fixture.intercept.held, "Explicit drop confirmation must still reach the backend.");
}

void test_script_buffer_and_resize() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.escape(keys[3]);
    ui.key('n');
    type_keys(ui, "send c2s 0x34 0000\n");

    require(ui.editing_script(), "The terminal shell must recognize script editing before dispatching proxy shortcuts.");

    ui.escape(keys[0]);

    require(contains_line(screen_lines(ui.render(80, 24)), "[F6 Scripts]") && fixture.script_runs == 0, "A function key during script editing must not execute or discard the buffer.");

    ui.back();

    require(!ui.editing_script(), "Finishing editing must restore ordinary shell shortcut handling.");

    require(contains_line(screen_lines(ui.render(80, 24)), "*unsaved*"), "Esc from script editing must retain the unsaved buffer.");

    ui.back();
    ui.escape(keys[3]);

    require(contains_line(screen_lines(ui.render(80, 24)), "send c2s 0x34 0000"), "Reopening scripts must preserve edits from the previous visit.");

    ui.key('s');
    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "*unsaved*"), "Cancelling Save As must not drop the script text.");

    ui.key('r');

    require(fixture.script_runs == 0 && contains_line(screen_lines(ui.render(80, 24)), "Save the script"), "Unsaved buffers must not run.");

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 35U}, std::pair{200U, 70U}}) {
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
    }

    require(contains_line(screen_lines(ui.render(40, 10)), "80 columns"), "Small terminals must show a resize message.");

    ui.key('e');

    require(ui.key(4) && !ui.can_quit(), "Ctrl+D must leave an unsaved script available for recovery.");
    require(contains_line(screen_lines(ui.render(80, 24)), "Save or discard"), "An interrupted quit must explain how to keep or discard the draft.");

    ui.back();
    ui.key('d');
    ui.key('y');
    require(ui.can_quit(), "Explicit discard must allow quitting.");
    fixture.sessions.clear();
    ui.refresh();
    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "No active Minecraft connection"), "Session closure must release the displayed packet snapshot.");
}

void test_listener_reset_preserves_local_work() {
    FileDirectory directory;
    WorkspaceFixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");

    ui.refresh();
    ui.key('b');
    ui.key('w');
    ui.key('h');
    ui.escape(keys[3]);
    ui.key('n');
    type_keys(ui, "protocol 772\nsend c2s 0x34 0005\n");
    ui.key(7);

    require(contains_line(screen_lines(ui.render(120, 30)), "Save and run as"), "The fixture must have a pending Save and run action.");

    ui.reset_connection();

    require(
        !ui.selected_session() &&
        !ui.editing_script() &&
        fixture.script_runs == 0 &&
        fixture.sends == 0,
        "Listener reset must clear the connection and pending execution without sending or running anything."
    );

    ui.escape(keys[3]);

    auto frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "*unsaved*") && contains_line(screen_lines(frame), "send c2s 0x34 0005"), "Listener reset must retain the unsaved script buffer.");

    ui.key(m1tmc::TERMINAL_KEY_SAVE);
    type_keys(ui, "retained");
    ui.key('\r');

    require(std::filesystem::exists(directory.root / "scripts" / "retained.m1t") && fixture.script_runs == 0, "Saving after a reset must not resume a cancelled Save and run action.");

    ui.escape(keys[0]);
    ui.refresh();

    require(ui.selected_session() == 2, "The later connection may reuse the old numeric session slot.");

    ui.key('2');

    require(contains_line(screen_lines(ui.render(120, 30)), "c2s 0x34"), "Hidden packet rules must survive listener reset.");

    ui.key('3');

    require(contains_line(screen_lines(ui.render(120, 30)), "Watched types | 1/32"), "Watched packet rules must survive listener reset.");

    ui.key('1');
    ui.key('B');

    require(contains_line(screen_lines(ui.render(120, 30)), "No matching pins."), "A reused numeric session must not inherit pinned packets from the old listener.");

    ui.reset_connection();
    ui.escape(keys[3]);
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "retained.m1t") && contains_line(screen_lines(frame), "send c2s 0x34 0005"), "Repeated listener cleanup must preserve the loaded script and its saved snapshot.");
}

void test_listener_reset_cancels_packet_actions() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('n');
    ui.key('s');

    require(contains_line(screen_lines(ui.render(120, 30)), "SEND draft 1"), "The fixture must have a pending packet send.");

    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[1]);
    ui.key('\r');

    require(fixture.sends == 0, "A draft with a reused ID must not inherit an old send confirmation.");

    ui.back();
    ui.key('e');
    ui.key(21);
    type_keys(ui, "0005");

    require(contains_line(screen_lines(ui.render(120, 30)), "UNSAVED local bytes"), "The fixture must have an unapplied byte edit.");

    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[1]);

    require(fixture.drafts.find(1)->packet.payload.back() == byte{0} && fixture.sends == 0, "Listener cleanup must discard a pending byte edit without applying it to a reused draft.");

    fixture.intercept.held = fixture.history.find(1);
    ui.escape(keys[2]);
    ui.key('f');

    require(contains_line(screen_lines(ui.render(120, 30)), "Enter Confirm"), "The fixture must have a pending held-packet release.");

    ui.reset_connection();
    ui.refresh();
    ui.escape(keys[2]);
    ui.key('\r');

    require(fixture.interception_commands == 0, "Listener cleanup must cancel pending interception actions.");
}

}

using namespace m1tmc::test::navigation;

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
        test_test_run_file_mouse_opening();
        test_packet_program_journey();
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
