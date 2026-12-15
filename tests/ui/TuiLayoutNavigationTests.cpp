// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiNavigationTestSupport.hpp"

namespace m1tmc::test::navigation {

void test_remaining_workspace_layouts() {
    FileDirectory directory;
    WorkspaceFixture fixture;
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

            require(contains_line(screen, "? Help"), "Every remaining workspace must retain a visible help action at minimum height.");

            if (
                index == 4 ||
                index == 5 ||
                index == 8
            ) {
                require(pane_divider(frame).stacked == (columns < 110), "Entity, Server and Runs lists must stack at narrow widths and split at wide widths.");
            }
        }
    }

    ui.escape(keys[2]);

    auto frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Known packet types") && contains_line(screen_lines(frame), "Enter Review rule"), "An idle Intercept view must expose packet selection and an explicit Arm action.");

    require(!contains_line(screen_lines(frame), "f Forward"), "An empty Intercept view must not offer a held-packet decision.");

    ui.key('f');

    require(fixture.interception_commands == 0, "An unavailable Forward shortcut must not issue an interception command.");

    ui.escape(keys[3]);
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No saved scripts."), "An empty Scripts directory must explain how to create a script.");

    require(!contains_line(screen_lines(frame), "r Run"), "The file list must offer file actions rather than an irrelevant Run button.");

    ui.key('r');

    require(fixture.script_runs == 0, "The file browser must never execute an unopened script.");

    ui.key('t');

    require(contains_line(screen_lines(ui.render(80, 24)), "No execution trace retained."), "An empty run trace must explain its state.");

    ui.escape(keys[6]);

    require(contains_line(screen_lines(ui.render(80, 24)), "Application output (all connections)"), "Logs must identify their scope independently of the selected session.");

    ui.escape(keys[4]);
    fixture.sessions.clear();
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No Minecraft connection selected.") && contains_line(screen_lines(frame), "Entity snapshots were cleared."), "A disconnected Entity view must show both an empty list and the reason.");
    require(
        fixture.sends == 0 &&
        fixture.script_runs == 0 &&
        fixture.interception_commands == 0,
        "Layout and empty-state navigation must remain passive."
    );
}

void test_pane_dragging_and_preferences() {
    WorkspaceFixture fixture;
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

    require(wide.x >= original.x + 15 && contains_line(screen_lines(frame), "Following live traffic"), "A divider drag must resize the panes without pausing or selecting traffic.");

    const auto saved = m1tmc::load_tui_preferences(preferences_file);

    require(saved && saved->panes.at("packets.live").width_percent.has_value(), "Releasing the divider must persist this view's width proportion.");

    drag_divider(ui, wide, -10, false);
    ui.key(27);

    require(pane_divider(ui.render(120, 40)).x == wide.x && m1tmc::load_tui_preferences(preferences_file) == *saved, "Esc must restore an unfinished drag without navigating or saving it.");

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

    require(
        orientations &&
        orientations->panes.at("packets.live").width_percent &&
        orientations->panes.at("packets.live").height_percent,
        "Width and height preferences must coexist for the same view."
    );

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

    require(contains_line(screen_lines(frame), "Layout controls") && contains_line(screen_lines(frame), "r Reset pane sizes"), "Layout reset and color controls must be available by mouse.");

    click(ui, frame, "r Reset pane sizes");
    frame = ui.render(120, 40);

    require(pane_divider(frame).x == original.x, "Reset must restore the current view's default pane width.");

    ui.key('?');
    ui.back();
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Layout controls"), "Esc from help must restore open layout controls first.");

    click(ui, frame, contains_line(screen_lines(frame), "c Packet colors: on") ? "c Packet colors: on" : "c Packet colors: off");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "c Packet colors: off"), "The packet color toggle must show its current state.");

    const auto reset = m1tmc::load_tui_preferences(preferences_file);

    require(
        reset &&
        !reset->packet_colors &&
        !reset->panes.contains("packets.live") &&
        reset->panes.at("packets.catalog") == catalog_size,
        "Reset and color changes must persist while preserving other views' proportions."
    );

    ui.back();
    frame = ui.render(120, 40);

    require(!contains_line(screen_lines(frame), "Layout controls") && contains_line(screen_lines(frame), "[1 Live]"), "Esc must close layout controls before leaving the current view.");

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
    require(
        fixture.drafts.snapshot().empty() &&
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Presentation changes must not create drafts or trigger network actions."
    );
}

void test_byte_divider_preferences() {
    WorkspaceFixture fixture;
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

    require(!contains_line(screen_lines(frame), "00000000") && contains_line(screen_lines(frame), "Payload offset 0"), "Wheeling in read-only bytes must preserve selection while moving the visible grid.");

    ui.escape("\x1b[C");
    frame = ui.render(160, 40);

    require(contains_line(screen_lines(frame), "00000000") && contains_line(screen_lines(frame), "Payload offset 1"), "Keyboard navigation must reveal the selected byte again.");

    drag_divider(ui, original, 8);
    frame = ui.render(160, 40);

    require(pane_divider(frame).x == original.x + 8 && m1tmc::load_tui_preferences(preferences_file)->panes.contains("bytes"), "Read-only byte dividers must resize and save through the shared preference store.");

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
    require(m1tmc::load_tui_preferences(preferences_file)->panes.at("bytes").width_percent < before_edit, "Divider resizing during byte editing must save the new width.");
    require(fixture.drafts.find(1)->packet.payload == large.original.payload && fixture.sends == 0, "Divider resizing during byte editing must preserve the draft without sending.");

    ui.key(27);
    frame = ui.render(80, 24);

    const auto stacked = pane_divider(frame);

    require(stacked.stacked, "Byte details must stack on an 80-column terminal.");

    drag_divider(ui, stacked, 1);
    ui.render(80, 24);

    require(m1tmc::load_tui_preferences(preferences_file)->panes.at("bytes").height_percent.has_value(), "Byte panes must save narrow-terminal height separately from width.");
}

void test_packet_and_repeater_responsive_layout() {
    WorkspaceFixture fixture;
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

    require(contains_line(screen_lines(frame), "No local drafts for this connection.") && contains_line(screen_lines(frame), "v Open packets"), "An empty Repeater must offer a readable first-draft workflow and a clickable packet-list action.");

    click(ui, frame, "v Open packets");
    ui.key('n');

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        assert_layout(screen_lines(ui.render(dimensions.first, dimensions.second)), dimensions.second, dimensions.first);
    }
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "[original]") &&
        contains_line(screen_lines(frame), "Sending: ready") &&
        contains_line(screen_lines(frame), "Edits stay local"),
        "Repeater must distinguish source bytes, connection readiness and local editing."
    );
    require(contains_line(screen_lines(frame), "slotId: 0") && !contains_line(screen_lines(frame), "Last send: none"), "At 80 columns the draft field must be visible without scrolling past duplicate status.");

    ui.key('e');
    ui.key(21);
    type_keys(ui, "0005");
    ui.key('\r');
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "Saved to draft") &&
        fixture.sends == 0 &&
        fixture.drafts.find(1)->packet.payload.back() == byte{5},
        "Grid Apply must validate and save to the draft without sending."
    );

    ui.key('u');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "[edited]"), "Returning from bytes must refresh the draft's edited badge.");

    ui.key('c');
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Original vs edited") && contains_line(screen_lines(frame), "c Show edited"), "Comparison must have a clear return action.");

    ui.key('r');

    require(contains_line(screen_lines(ui.render(80, 24)), "[original]") && fixture.sends == 0, "Resetting a draft must restore its original badge without sending.");
}

void test_pane_scrolling_and_boundaries() {
    WorkspaceFixture fixture;
    auto opaque = packet(2, 0);
    opaque.original.identifier = 32767;
    opaque.original.payload.assign(512, std::byte{0x41});
    fixture.history.record(opaque);

    auto ui = fixture.workspace();

    ui.refresh();

    auto frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "#2 | c2s"), "The newest retained packet must initially be selected.");

    ui.mouse(mouse_at(frame, "Name:", 65));

    auto scrolled = ui.render(80, 24);

    require(
        scrolled != frame &&
        !contains_line(screen_lines(scrolled), "Name:") &&
        contains_line(screen_lines(scrolled), ">   2 c2s"),
        "Wheeling over details must scroll their text and preserve packet selection."
    );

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

    require(contains_line(screen_lines(frame), "ASCII (. = non-printable): AAAAAAAA"), "Every byte interpretation must remain reachable below an 80x24 terminal header.");

    ui.key('u');
    frame = ui.render(80, 24);
    click(ui, frame, "n New draft");
    frame = ui.render(80, 24);
    click(ui, frame, "s Send custom packet");
    frame = ui.render(80, 24);
    ui.mouse(mouse_at(frame, "[original]", 65));

    require(fixture.sends == 0 && contains_line(screen_lines(ui.render(80, 24)), "SEND draft 1"), "Mouse scrolling during confirmation must not change or consume the send action.");
}

}
