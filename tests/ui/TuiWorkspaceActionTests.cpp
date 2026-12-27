// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiNavigationTestSupport.hpp"

#include <boost/asio/io_context.hpp>

namespace m1tmc::test::navigation {

void test_nested_byte_navigation() {
    WorkspaceFixture fixture;
    FileDirectory directory;
    m1tmc::PacketVariationWorkspace variants;

    unsigned stops = 0;
    m1tmc::PacketVariationWorkspaceAccess access;
    access.generate = [&](auto, auto id, const auto& recipe) { return variants.generate(fixture.drafts, id, recipe); };
    access.stop = [&](auto) {
        ++stops;

        return string("No active experiment.");
    };
    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_packet_testing(access, directory.root / "scripts");
    ui.refresh();
    ui.key('n');
    ui.key('M');
    ui.escape("\x1b[B");
    ui.key('\r');
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type_keys(ui, "0,1");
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

        require(contains_line(screen_lines(frame), "Bytes | Read-only snapshot"), "The selected case must open its existing byte inspector.");

        ui.mouse(byte_pointer(frame, 1, 0));
        frame = ui.render(columns, 36);

        require(contains_line(screen_lines(frame), "Payload offset 1 | selected 1 of 1 B"), "Mouse selection in a nested inspector must select the clicked byte, using its actual column.");

        ui.mouse(byte_pointer(frame, 0, 4));
        frame = ui.render(columns, 36);

        require(contains_line(screen_lines(frame), "Payload offset 0 | selected 2 of 2 B"), "Nested inspectors must preserve Shift-click range selection.");

        ui.key('?');
        frame = ui.render(columns, 36);

        require(contains_line(screen_lines(frame), "Byte inspector") && !contains_line(screen_lines(frame), "g recipe"), "Help must describe the active byte inspector rather than its source workspace.");

        ui.back();

        require(contains_line(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must close Help before leaving its source inspector.");

        ui.key(m1tmc::TERMINAL_KEY_LAYOUT);

        require(contains_line(screen_lines(ui.render(columns, 36)), "r Reset pane sizes"), "Nested inspectors must expose shared layout controls.");

        ui.back();

        require(contains_line(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must close layout controls before the inspector.");

        ui.back();

        require(!contains_line(screen_lines(ui.render(columns, 36)), "Bytes | Read-only snapshot"), "Escape must return to the inspector's source view.");
    };
    for (const size_t columns : {80, 120, 160}) {
        inspect(columns);

        require(contains_line(screen_lines(ui.render(columns, 36)), "Case 2 | slotId=1") && stops == 0, "Closing variant bytes must preserve the selected experiment without stopping execution.");
    }

    ui.back();

    require(contains_line(screen_lines(ui.render(120, 36)), "Repeater") && stops == 0, "Leaving a local preview must restore Repeater without stopping an unrelated or absent run.");

    m1tmc::PacketTestRunSnapshot saved;
    saved.run_id = 9;
    saved.session = 2;
    saved.batch_id = variants.snapshot()->id;
    saved.context = variants.snapshot()->source.context;
    saved.source_sequence = 1;
    saved.status = m1tmc::PacketTestRunStatus::Stopped;
    saved.options.last_case = 2;

    for (const auto& item : variants.snapshot()->cases) {
        saved.cases.push_back({item.index, m1tmc::PacketTestRunCaseStatus::Pending, {}, {}, item.packet});
    }
    require(m1tmc::save_packet_test_run_evidence(directory.root / "campaigns" / "bytes.json", saved).has_value(), "Saved byte-navigation fixture must persist.");

    ui.escape(keys[8]);
    ui.key('\r');
    ui.key('j');

    for (const size_t columns : {80, 120, 160}) {
        inspect(columns);

        require(contains_line(screen_lines(ui.render(columns, 36)), "Case 2 | Not attempted"), "Closing saved bytes must retain the selected historical result.");
    }
    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0 &&
        stops == 0,
        "Inspector navigation must never send, run scripts or stop its source experiment."
    );
}

void test_packet_program_journey() {
    WorkspaceFixture fixture;
    FileDirectory directory;
    m1tmc::PacketVariationWorkspace variants;
    boost::asio::io_context context;

    unsigned queued = 0;
    m1tmc::PacketTestRunRunner runner(context, [&](uint64_t session, const auto&, auto, uint64_t) -> expected<uint64_t, string> {
            require(session == 2, "Experiment writes must retain the source session.");
            return 700 + ++queued; }, [&](uint64_t number) -> std::optional<SessionSnapshot> {
            const auto session = std::ranges::find(fixture.sessions, number, &SessionSnapshot::number);
            return session == fixture.sessions.end() ? std::nullopt : std::optional<SessionSnapshot>(*session); });
    m1tmc::PacketVariationWorkspaceAccess access;
    access.generate = [&](auto, auto draft, const auto& recipe) { return variants.generate(fixture.drafts, draft, recipe); };
    access.run = [&](auto number, auto batch, const auto& options) {
        require(variants.snapshot() && variants.snapshot()->id == batch, "A run must use the reviewed variant batch.");

        return runner.start(number, *variants.snapshot(), options);
    };
    access.test_run = [&] { return runner.snapshot(); };
    access.stop = [&](auto) { return runner.stop(); };

    auto ui = fixture.workspace(directory.root / "scripts");
    ui.set_packet_testing(access, directory.root / "scripts");
    ui.refresh();
    ui.key('n');

    auto frame = ui.render(120, 36);
    click(ui, frame, "M Packet variation testing");
    frame = ui.render(120, 36);

    require(contains_line(screen_lines(frame), "Create variants") && !contains_line(screen_lines(frame), "Variation settings:"), "Repeater must open a compact, structured variation form without requiring recipe syntax.");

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
    type_keys(ui, "1,9,2");
    ui.key('\r');
    frame = ui.render(120, 36);
    click(ui, frame, "G Generate variants");
    frame = ui.render(120, 36);

    require(
        variants.snapshot() &&
        variants.snapshot()->cases.size() == 3 &&
        queued == 0 &&
        contains_line(screen_lines(frame), "Invalid edit"),
        "Structured values must generate valid and invalid cases without transmitting."
    );
    require(!contains_line(screen_lines(frame), variants.snapshot()->id), "Batch hashes must not dominate the default case overview.");

    click(ui, frame, "s Test selection");
    ui.key('\r');

    require(contains_line(screen_lines(ui.render(120, 36)), "All generated cases"), "Test selection must offer all generated cases explicitly.");

    ui.key('\r');
    frame = ui.render(120, 36);
    click(ui, frame, "Last case      ");
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Change");
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type_keys(ui, "2");
    ui.key('\r');

    for (const auto label : {"Delay          ", "Observe after  "}) {
        frame = ui.render(120, 36);
        click(ui, frame, label);
        frame = ui.render(120, 36);
        click(ui, frame, "Enter Change");
        ui.key(m1tmc::TERMINAL_KEY_CLEAR);
        type_keys(ui, "0");
        ui.key('\r');
    }
    frame = ui.render(120, 36);
    click(ui, frame, "c Review run");

    require(queued == 0 && contains_line(screen_lines(ui.render(120, 36)), "Confirm test run"), "Reviewing an experiment must not start it.");

    ui.key(m1tmc::TERMINAL_KEY_ESCAPE);

    require(queued == 0 && contains_line(screen_lines(ui.render(120, 36)), "Test settings"), "Cancelling confirmation must retain editable settings.");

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

    require(
        runner.snapshot().status == m1tmc::PacketTestRunStatus::Completed &&
        queued == 1 &&
        contains_line(screen_lines(frame), "Selected: 2") &&
        contains_line(screen_lines(frame), "skipped: 1") &&
        contains_line(screen_lines(frame), "not selected 1") &&
        contains_line(screen_lines(frame), "Socket writes: 1"),
        "Completed lifecycle must keep invalid and unselected generated cases distinct from confirmed socket writes."
    );
    require(contains_line(screen_lines(frame), "Not selected") && !contains_line(screen_lines(frame), "Outside range"), "An unselected case must not appear to have a transmission outcome.");

    click(ui, frame, "E Save results");
    ui.key(m1tmc::TERMINAL_KEY_CLEAR);
    type_keys(ui, (directory.root / "campaigns" / "experiment.json").string());
    ui.key('\r');

    require(std::filesystem::exists(directory.root / "campaigns" / "experiment.json"), "Experiment results must use the existing evidence format.");

    ui.escape(keys[8]);
    frame = ui.render(120, 36);
    click(ui, frame, "Enter Open file");
    frame = ui.render(120, 36);

    require(
        contains_line(screen_lines(frame), "Saved test run 1") &&
        contains_line(screen_lines(frame), "read-only") &&
        contains_line(screen_lines(frame), "Written to socket") &&
        !contains_line(screen_lines(frame), variants.snapshot()->id),
        "Saved results must reopen as concise historical case summaries without raw provenance by default."
    );

    for (const auto columns : {80, 120, 160}) {
        assert_layout(screen_lines(ui.render(columns, 24)), 24, columns);
    }
    require(
        queued == 1 &&
        fixture.sends == 0 &&
        fixture.script_runs == 0,
        "Saving, reopening and resizing results must never execute an experiment or send the source draft."
    );
}

void test_repeater_and_intercept_direct_controls() {
    WorkspaceFixture fixture;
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
    type_keys(ui, "5");
    frame = ui.render(120, 40);
    click(ui, frame, "Enter Apply");

    require(fixture.drafts.find(1)->packet.payload[1] == byte{5} && fixture.sends == 0, "Mouse field selection must use the existing local editor and send nothing.");

    ui.key('c');
    frame = ui.render(120, 40);
    click(ui, frame, "slotId: 0 -> 5");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Field: slotId") && contains_line(screen_lines(frame), "Payload offset 0"), "A changed field must open its mapped bytes in the existing inspector.");

    ui.key('f');
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Original and edited bytes"), "Entering Bytes from comparison must preserve the original/edited representation.");

    ui.key('e');
    ui.key(21);
    type_keys(ui, "0006");
    ui.key('\r');

    require(fixture.drafts.find(1)->packet.payload[1] == byte{6} && fixture.sends == 0, "The existing byte editor must update the same local draft without sending.");

    ui.key(27);
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "[F2 Repeater]") && contains_line(screen_lines(frame), "slotId: 0 -> 6"), "Esc from draft Bytes must restore the selected draft and its refreshed comparison without waiting for a timer tick.");

    ui.key('E');
    ui.key('u');
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Field: slotId"), "Keyboard field selection must open the same mapped bytes.");

    ui.key(27);
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Packet fields") && contains_line(screen_lines(frame), "Enter Edit value"), "Leaving mapped Bytes must restore the field-selection context.");

    ui.key(27);
    ui.escape(keys[2]);
    frame = ui.render(80, 24);
    click(ui, frame, "R Settings");
    frame = ui.render(80, 24);
    click(ui, frame, "Packet ID   ");
    ui.key(21);
    type_keys(ui, "0x34");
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

    require(
        contains_line(screen_lines(frame), "[F3 Intercept]") &&
        contains_line(screen_lines(frame), "Held sequence 42") &&
        fixture.interception_commands == 0,
        "Esc from held Bytes must preserve the interception decision without resolving or leaving it."
    );
}

void test_interception_browser_mouse_selection() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.escape(keys[2]);

    for (const size_t width : {80, 120, 160}) {
        const auto frame = ui.render(width, 24);

        require(contains_line(screen_lines(frame), "Known packet types") && contains_line(screen_lines(frame), "Hold until released"), "The browser and prepared timeout must remain visible at minimum terminal height.");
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

    require(mouse_at(frame, label, 0) == position && fixture.interception_commands == 0, "Clicking a visible catalog row must keep the viewport stationary and send no interception command.");

    ui.escape("\x1b[B");
    frame = ui.render(120, 40);

    require(fixture.interception_commands == 0 && contains_line(screen_lines(frame), "Prepared target:"), "Keyboard browsing must prepare another target without arming.");

    click(ui, frame, "/ Search");
    type_keys(ui, "keep_alive");
    ui.key('\r');
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "keep_alive") && fixture.interception_commands == 0, "Mouse-opened catalog search must remain local.");

    click(ui, frame, "Enter Review rule");
    frame = ui.render(120, 40);

    require(fixture.interception_commands == 0, "The visible Arm action must first review the selected rule.");

    click(ui, frame, "Enter Hold next matching packet");

    require(fixture.interception_commands == 1 && fixture.intercept.armed, "Confirming the visible Arm action must invoke the existing control layer once.");
}

void test_held_field_mouse_selection() {
    WorkspaceFixture fixture;
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x1d, vector<byte>(25)}, false};

    auto ui = fixture.workspace();

    ui.refresh();
    ui.escape(keys[2]);

    auto frame = ui.render(120, 40);
    ui.navigate(4);
    frame = ui.render(120, 40);

    const auto toolbar_position = mouse_at(frame, "f Forward original", 0);
    const auto position = mouse_at(frame, "y = 0", 0);
    ui.mouse(position);
    frame = ui.render(120, 40);

    require(
        mouse_at(frame, "y = 0", 0) == position &&
        contains_line(screen_lines(frame), "Field: y") &&
        fixture.interception_commands == 0,
        "Mouse field selection must preserve the viewport, update context and issue no control command."
    );
    require(mouse_at(frame, "f Forward original", 0) == toolbar_position, "Changing the selected field must keep the action toolbar anchored.");

    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Set y = 0") && fixture.interception_commands == 0, "Enter must open a prefilled value editor that remains usable at minimum width.");

    ui.key(27);
    ui.escape("\x1b[B");
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Field: z"), "Keyboard navigation must select the neighboring decoded field.");
}

void test_held_packet_action_strip() {
    for (const size_t width : {80, 120, 160}) {
        WorkspaceFixture fixture;
        fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};

        auto ui = fixture.workspace();

        ui.refresh();
        ui.escape(keys[2]);

        auto frame = ui.render(width, 24);

        require(frame.find("Held original packet") < frame.find("f Forward") && frame.find("d Drop") < frame.find("Shift+Tab actions"), "Held actions must appear below packet content and above the shortcut footer.");

        click(ui, frame, "f Forward");
        frame = ui.render(width, 24);

        require(contains_line(screen_lines(frame), "Enter: FORWARD ORIGINAL") && fixture.interception_commands == 0, "Mouse Forward must open the existing explicit confirmation and send nothing.");
        require(!contains_line(screen_lines(frame), "d Drop") && fixture.interception_commands == 0, "Release controls must be replaced by confirmation actions while a decision is pending.");

        ui.key(27);
        frame = ui.render(width, 24);
        click(ui, frame, "e Edit hex");
        frame = ui.render(width, 24);

        require(
            contains_line(screen_lines(frame), "OVERWRITE") &&
            ui.caret().has_value() &&
            !contains_line(screen_lines(frame), "Hex:") &&
            fixture.interception_commands == 0,
            "Mouse Edit must open the shared grid editor without releasing traffic."
        );

        ui.key(27);
        ui.key('u');
        frame = ui.render(width, 24);
        click(ui, frame, "d Drop");
        fixture.intercept.held.reset();
        ui.refresh();
        ui.key('\r');
        frame = ui.render(width, 24);

        require(fixture.interception_commands == 0 && !contains_line(screen_lines(frame), "f Forward"), "Expiry must remove held decisions and invalidate their pending confirmation.");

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
    WorkspaceFixture fixture;
    fixture.intercept.held = PacketHistoryEntry{42, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{7}}}, false};

    auto ui = fixture.workspace();

    ui.refresh();
    ui.escape(keys[2]);

    auto frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "[f Forward original]") && contains_line(screen_lines(frame), "[r Reset]"), "Primary release and disabled Reset must appear as recognizable compact controls.");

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

    require(contains_line(screen_lines(frame), "slotId = 7") && fixture.intercept.held, "Leaving toolbar focus must retain the held packet and field editor.");

    ui.key('\r');
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Set slotId = 7"), "Enter outside toolbar focus must continue to edit the selected field.");

    ui.key(27);
    fixture.intercept.edited = m1tmc::MinecraftPacket{0x34, {byte{0}, byte{5}}};
    ++fixture.intercept.edit_revision;
    ui.refresh();
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "[f Forward modified packet]"), "Local modifications must give Forward contextual wording.");

    click(ui, frame, "f Forward modified packet");
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "FORWARD MODIFIED PACKET") && fixture.interception_commands == 0, "Edited Forward must retain its explicit confirmation.");

    ui.key(27);
    ui.render(120, 30);
    ui.escape("\x1b[Z");
    ui.render(120, 30);
    ui.key('\t');
    ui.render(120, 30);
    ui.key('\r');

    require(
        fixture.interception_commands == 0 &&
        fixture.intercept.held &&
        contains_line(screen_lines(ui.render(120, 30)), "FORWARD MODIFIED PACKET"),
        "Keyboard toolbar activation must open the existing release confirmation without sending."
    );
}

void test_entity_row_selection() {
    WorkspaceFixture fixture;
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

    require(contains_line(screen_lines(frame), "Type: Fox") && !contains_line(screen_lines(frame), "paused snapshot"), "Clicking a visible entity must update its overview while observation remains live.");

    snapshot.entries[1].last_sequence = 100;
    snapshot.entries[1].name = "Nearby Fox";
    ui.refresh();
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "Name: Nearby Fox") && !contains_line(screen_lines(frame), "paused snapshot"), "Mouse selection must retain the same lifetime and receive live identity updates when sorting changes its row.");

    snapshot.entries[1].last_sequence = 0;
    ui.refresh();
    ui.render(120, 40);
    ui.key('\r');

    require(contains_line(screen_lines(ui.render(120, 40)), "Entity events"), "Enter must open the selected entity timeline.");

    ui.key(27);

    require(contains_line(screen_lines(ui.render(120, 40)), "Type: Fox"), "Esc must return from a timeline to the same selected entity.");

    ui.escape("\x1b[A");

    require(contains_line(screen_lines(ui.render(120, 40)), "Type: Zombie"), "Keyboard navigation must preserve the same entity selection model.");
}

void test_document_mouse_caret() {
    WorkspaceFixture fixture;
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

    require(
        !ui.caret() &&
        fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} &&
        fixture.sends == 0,
        "Applying a mouse-positioned edit must update the draft, hide the caret, and send nothing."
    );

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

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0, "Old click areas after resizing must not modify or send a packet.");
}

void test_grid_restore_after_rejected_paste() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('n');
    ui.key('e');

    const string oversized_paste(512 * 1024, '0');

    m1tmc::test::paste_text(ui, oversized_paste);

    ui.finish_paste();

    require(contains_line(screen_lines(ui.render(120, 30)), "paste is too large"), "Oversized paste must be rejected without applying its prefix.");

    ui.key(m1tmc::TERMINAL_KEY_RELOAD);

    m1tmc::test::paste_text(ui, string("0005"));

    ui.finish_paste();

    require(!contains_line(screen_lines(ui.render(120, 30)), "paste is too large"), "Restore must clear obsolete overflow state before accepting another paste.");

    ui.key(m1tmc::TERMINAL_KEY_SAVE);

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0, "A valid paste after Restore must apply locally through the existing draft path and send nothing.");
}

void test_repeater_grid_paste() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('n');
    ui.key('e');

    auto frame = ui.render(80, 24);

    require(ui.caret().has_value() && contains_line(screen_lines(frame), "OVERWRITE"), "Repeater Hex must enter the grid editor directly.");

    ui.escape("\x1b[C");
    ui.escape("\x1b[C");
    ui.paste('0');
    ui.paste('5');
    ui.finish_paste();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "05") && fixture.drafts.find(1)->packet.payload.back() == byte{0}, "Completing bracketed paste must update the working grid without applying or sending.");

    ui.key(19);

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0, "Grid Apply must use the draft control path and preserve unrelated bytes.");

    ui.key('u');

    require(contains_line(screen_lines(ui.render(80, 24)), "[edited]"), "Back must restore the selected edited draft.");
}

void test_shared_workspace_interactions() {
    for (const std::size_t width : {80, 120, 160}) {
        WorkspaceFixture fixture;
        auto ui = fixture.workspace();

        ui.refresh();

        auto frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "[Shift+F10 Actions]") && !contains_line(screen_lines(frame), "Ctrl+A"), "Actions must be a visible control with an editing-safe keyboard alternative.");

        ui.key(1);

        require(!contains_line(screen_lines(ui.render(width, 30)), "Copy packet details"), "Ctrl+A must not open item Actions.");

        click(ui, frame, "1 c2s");
        frame = ui.render(width, 30);
        ui.mouse(mouse_at(frame, "1 c2s", 0));
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "Payload offset"), "Double-clicking a packet must open its existing byte inspector without sending.");

        ui.key(27);
        ui.key('n');
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "[Enter Fields]") && !contains_line(screen_lines(frame), "[E Fields]"), "Repeater must expose one primary field action while retaining its legacy shortcut.");

        ui.escape("\x1b[Z");
        ui.render(width, 30);
        ui.key('\r');
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "Packet fields"), "Keyboard toolbar activation must open draft fields without sending.");

        ui.key('\r');
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "Set slotId") && !contains_line(screen_lines(frame), "[Edit value]"), "Actions must not interrupt a field editor or replace its input context.");

        ui.key(27);
        ui.render(width, 30);

        require(
            fixture.sends == 0 &&
            fixture.interception_commands == 0 &&
            fixture.script_runs == 0,
            "Selection, inspection, field preparation and cancellation must perform no network operation."
        );

        for (const auto key : keys) {
            ui.escape(key);
            frame = ui.render(width, 30);
            assert_layout(screen_lines(frame), 30, width);

            require(contains_line(screen_lines(frame), "Shift+Tab actions"), "Every workspace must expose keyboard access to its action toolbar.");

            ui.escape("\x1b[Z");
            ui.render(width, 30);
            ui.key(27);
        }
    }
}

void test_field_actions_override_toolbar_focus() {
    WorkspaceFixture fixture;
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

    require(contains_line(screen_lines(frame), "[Edit value]"), "Held field Actions must offer the selected field's editor.");

    ui.key('\r');
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "Set slotId = 7") && fixture.interception_commands == 0, "A menu's Enter action must edit the clicked field even when Forward previously had toolbar focus.");
}

}
