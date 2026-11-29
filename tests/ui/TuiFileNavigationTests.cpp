// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiNavigationTestSupport.hpp"

#include <fstream>
#include <iterator>
#include <thread>

namespace m1tmc::test::navigation {

void test_file_mouse_opening() {
    FileDirectory directory;
    std::ofstream(directory.root / "scripts/first.m1t") << "# first script\nwait 1\n";
    std::ofstream(directory.root / "scripts/second.m1t") << "# second script\nwait 2\n";

    WorkspaceFixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");

    ui.refresh();
    ui.escape(keys[3]);

    auto frame = ui.render(80, 24);
    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Saved scripts") && !contains_line(screen_lines(frame), "# second script"), "A single click must select a script without opening it.");

    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "Script buffer") &&
        contains_line(screen_lines(frame), "# second script") &&
        fixture.script_runs == 0,
        "A double-click must open the exact selected script without running it."
    );

    ui.key('e');
    type_keys(ui, "# unsaved ");
    ui.key(5);
    ui.key('f');
    frame = ui.render(80, 24);
    click(ui, frame, "first.m1t");
    click(ui, frame, "first.m1t");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Unsaved edits: save or discard") && contains_line(screen_lines(frame), "*unsaved*"), "Double-click loading must honor the existing unsaved-buffer guard.");

    ui.key('f');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "# unsaved # second script"), "A blocked double-click must retain the exact edited script buffer.");

    ui.key('d');
    ui.key('y');
    ui.key('f');
    frame = ui.render(80, 24);
    click(ui, frame, "first.m1t");
    click(ui, frame, "first.m1t");

    require(contains_line(screen_lines(ui.render(80, 24)), "# first script"), "Two complete clicks received before redraw must open the intended file once.");

    ui.key('f');
    frame = ui.render(120, 40);
    click(ui, frame, "first.m1t");
    ui.key('j');
    frame = ui.render(120, 40);
    click(ui, frame, "first.m1t");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Keyboard navigation must break a pending double-click.");

    click(ui, ui.render(120, 40), "second.m1t");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Clicks on two different files must only change selection.");

    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Two clicks outside the double-click interval must not open a file.");

    ui.key('f');
    ui.key('f');
    frame = ui.render(120, 40);

    const auto pressed = mouse_at(frame, "second.m1t", 0);
    ui.mouse(pressed);
    ui.render(120, 40);
    ui.mouse(pressed);

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Repeated press reports without release must not count as a double-click.");

    ui.mouse(mouse_at(frame, "second.m1t", 32));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Dragging must cancel a pending double-click.");

    ui.key('f');
    ui.key('f');
    frame = ui.render(120, 40);
    ui.mouse(mouse_at(frame, "second.m1t", 4));
    ui.mouse(mouse_at(frame, "second.m1t", 4));
    click(ui, ui.render(120, 40), "second.m1t");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved scripts"), "Shift-selection must never count toward file opening.");

    ui.render(80, 24);
    click(ui, ui.render(80, 24), "second.m1t");

    require(contains_line(screen_lines(ui.render(80, 24)), "Saved scripts"), "Resizing must break a pending double-click.");

    ui.render(40, 10);
    click(ui, frame, "second.m1t");
    frame = ui.render(80, 24);
    click(ui, frame, "second.m1t");

    require(contains_line(screen_lines(ui.render(80, 24)), "Saved scripts"), "An undersized terminal must invalidate old file click targets.");

    ui.mouse(mouse_at(ui.render(80, 24), "Saved scripts", 0));
    click(ui, ui.render(80, 24), "second.m1t");

    require(contains_line(screen_lines(ui.render(80, 24)), "Saved scripts"), "Clicking outside the file rows must break a pending double-click.");
    require(fixture.script_runs == 0 && fixture.sends == 0, "File selection and opening must never run scripts or send drafts.");
}

void test_scrolled_file_mouse_opening() {
    FileDirectory directory;

    for (int index = 100; index < 140; ++index) {
        std::ofstream(directory.root / "scripts" / ("script-" + std::to_string(index) + ".m1t")) << "# opened " << index << '\n';
    }

    WorkspaceFixture fixture;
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

    require(contains_line(screen_lines(frame), "# opened " + target.substr(7, 3)) && fixture.script_runs == 0, "Double-click opening must survive refreshes, scrolling and the application header offset.");
}

void test_campaign_file_mouse_opening() {
    FileDirectory directory;
    const auto recipe = m1tmc::parse_packet_mutation_recipe("field slotId 0,1");

    require(recipe.has_value(), "The saved settings fixture must parse.");

    const m1tmc::PacketCampaignSettings settings{*recipe, {1, 2, 250, 7500, 500}};

    require(m1tmc::save_packet_campaign_settings(directory.root / "campaigns/settings.json", settings).has_value(), "The saved settings fixture must be written.");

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

    WorkspaceFixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_mutations({}, directory.root / "scripts");
    ui.refresh();
    ui.escape(keys[8]);

    auto frame = ui.render(120, 40);
    click(ui, frame, "settings.json");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Saved files") && !contains_line(screen_lines(frame), "Runs | experiment settings"), "A single click in Runs must only select a saved file.");

    click(ui, frame, "settings.json");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Runs | experiment settings") && contains_line(screen_lines(frame), "field slotId 0,1"), "Double-clicking Runs settings must open the saved content read-only.");

    ui.key('l');
    frame = ui.render(120, 40);
    click(ui, frame, "run.json");
    click(ui, frame, "run.json");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Saved experiment 9") && contains_line(screen_lines(frame), "1     Not attempted"), "Double-clicking a saved run must open its retained cases.");

    click(ui, frame, "1     Not attempted");
    click(ui, frame, "1     Not attempted");

    require(contains_line(screen_lines(ui.render(120, 40)), "Saved experiment 9"), "Campaign case rows must not act as file-opening targets.");

    ui.key('l');
    frame = ui.render(80, 24);
    click(ui, frame, "invalid.json");
    click(ui, frame, "invalid.json");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Saved files") && contains_line(screen_lines(frame), "Invalid"), "An invalid saved file must report its load error and keep the file list usable.");
    require(
        fixture.script_runs == 0 &&
        fixture.sends == 0 &&
        fixture.drafts.snapshot().empty(),
        "Opening saved settings or invalid files must never apply settings, create drafts or send packets."
    );
}

void test_script_mouse_caret() {
    FileDirectory directory;
    WorkspaceFixture fixture;
    auto ui = fixture.workspace(directory.root / "scripts");

    ui.refresh();
    ui.escape(keys[3]);
    ui.key('n');
    type_keys(ui, "# café 狐😀\nwait 1\n");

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

    require(
        ui.caret() &&
        ui.caret()->row + 1 == initial->row &&
        ui.caret()->column == 0,
        "A script click must position the caret on the clicked code line."
    );

    ui.escape("\x1b[F");
    ui.key(8);
    ui.key('2');
    ui.key(19);
    frame = ui.render(80, 24);

    require(!ui.caret(), "Opening Save As must hide the code caret.");

    type_keys(ui, "mouse-edited");
    ui.key('\r');

    require(
        !ui.caret() &&
        contains_line(screen_lines(ui.render(80, 24)), "wait 2") &&
        fixture.script_runs == 0,
        "Saving a mouse-positioned script edit must not run it."
    );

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

    require(!ui.caret() && contains_line(screen_lines(frame), "Saved scripts"), "A script file list must keep normal row selection and hide the edit caret.");

    click(ui, frame, "mouse-edited.m1t", 1);
    click(ui, frame, "mouse-edited.m1t", 1);

    require(
        contains_line(screen_lines(ui.render(120, 40)), "wait 2") &&
        fixture.script_runs == 0 &&
        fixture.sends == 0,
        "Double-click file opening must still work after script caret editing."
    );
}

}
