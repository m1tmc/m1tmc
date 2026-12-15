// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiNavigationTestSupport.hpp"

#include <ftxui/screen/terminal.hpp>

namespace m1tmc::test::navigation {

void test_packet_navigation_preserves_csi_and_ss3_key_sequences() {
    WorkspaceFixture fixture;

    for (uint64_t sequence = 2; sequence <= 24; ++sequence) {
        fixture.history.record(packet(sequence, static_cast<unsigned char>(sequence % 9)));
    }

    auto ui = fixture.workspace();

    ui.refresh();

    const auto selected = [&](uint64_t sequence) {
        return contains_line(screen_lines(ui.render(120, 40)), "#" + std::to_string(sequence) + " | c2s");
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
    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Navigating retained packets must not execute any forwarding, interception or script commands."
    );
}

void test_packet_filter_controls_and_pins() {
    WorkspaceFixture fixture;
    auto server_packet = packet(2, 1);
    server_packet.original.context.direction = PacketDirection::ServerToClient;
    server_packet.original.identifier = 0x0a;
    fixture.history.record(server_packet);

    auto ui = fixture.workspace();

    ui.refresh();

    auto frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Sending: ready") && !contains_line(screen_lines(frame), "Encryption:"), "Packet browsing must show sending readiness without repeating technical status.");

    click(ui, frame, "Ctrl+F Filters");
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "Display filters") &&
        contains_line(screen_lines(frame), "f Packet ID") &&
        contains_line(screen_lines(frame), "o Source"),
        "Display-filter controls must be reachable by mouse at minimum terminal size."
    );

    click(ui, frame, "f Packet ID");
    type_keys(ui, "0x34");
    ui.key('\r');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "ID 0x34") && !contains_line(screen_lines(frame), "2 s2c"), "A mouse-opened packet-ID filter must change only the displayed packet list.");

    click(ui, frame, "d Direction");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "client to server"), "Direction filters must explain their routing in words.");

    click(ui, frame, "d Direction");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No packets match these display filters."), "Combining ID and direction filters must show an empty list without selecting a placeholder row.");

    click(ui, frame, "Ctrl+F Done");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No packets match these display filters."), "A filtered empty packet view must explain how to recover.");

    ui.key(6);
    frame = ui.render(80, 24);
    click(ui, frame, "a Clear filters");
    ui.refresh();
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "1 c2s") &&
        contains_line(screen_lines(frame), "2 s2c") &&
        fixture.history.snapshot({}).entries.size() == 2,
        "Clearing display filters must restore retained packets without mutating history."
    );

    click(ui, frame, "x Hidden types");
    ui.back();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Ctrl+F Done"), "Esc must cancel filter input before closing the filter controls.");

    ui.key('?');
    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "Ctrl+F Done"), "Esc from contextual help must restore the filter controls.");

    ui.back();
    frame = ui.render(80, 24);
    click(ui, frame, "b Pin");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "[pin]") && contains_line(screen_lines(frame), "b Unpin"), "The selected packet must visibly show whether it is pinned.");

    click(ui, frame, "B Pinned");
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "Pinned packets | Temporary") &&
        contains_line(screen_lines(frame), "expire") &&
        !contains_line(screen_lines(frame), "Space Follow live"),
        "Pinned views must explain their session lifetime and omit ineffective live/pause controls."
    );

    click(ui, frame, "b Unpin");
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "No matching pins.") &&
        fixture.sends == 0 &&
        fixture.script_runs == 0,
        "Unpinning the last packet must leave a usable empty view without a network action."
    );
}

void test_packet_subsections() {
    WorkspaceFixture fixture;
    auto ui = fixture.workspace();

    ui.refresh();

    auto frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "[1 Live]") &&
        contains_line(screen_lines(frame), "2 Hidden") &&
        contains_line(screen_lines(frame), "3 Watchlist"),
        "F1 must expose clickable subsections at minimum terminal size."
    );

    click(ui, frame, "w Watch type");
    ui.key('h');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No packets match these display filters."), "Hiding must remove the selected type from Live.");

    click(ui, frame, "2 Hidden");
    ui.refresh();
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "[2 Hidden]") &&
        contains_line(screen_lines(frame), "c2s 0x34") &&
        !contains_line(screen_lines(frame), "n New draft"),
        "Hidden must display type rules and omit packet-only actions."
    );

    ui.key('n');
    ui.key('u');

    require(fixture.drafts.snapshot().empty(), "Packet shortcuts on type lists must never use a stale packet selection.");

    click(ui, ui.render(80, 24), "3 Watchlist");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "[3 Watchlist]") && contains_line(screen_lines(frame), "Watched types | 1/32"), "Watchlist must show the selected packet type.");

    click(ui, frame, "Enter Open traffic");
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Following watched traffic") && contains_line(screen_lines(frame), "1 c2s"), "Opening a watched type must show its traffic even when hidden from Live.");

    click(ui, frame, "u Bytes");
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Bytes | Read-only snapshot | sequence 1"), "The Bytes action must open the selected watched packet.");

    ui.back();

    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Watched traffic paused") && contains_line(screen_lines(frame), "#1 | c2s"), "Closing the inspector must return to the watched stream and preserve the selected packet.");

    require(contains_line(screen_lines(frame), "Enter Inspect"), "Watched traffic must advertise the same inspection action as a packet row.");

    ui.key('\r');

    require(contains_line(screen_lines(ui.render(80, 24)), "Bytes | Read-only snapshot"), "Enter in watched traffic must inspect the packet, consistently with Live and double-click.");

    ui.back();
    ui.back();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Watched types | 1/32"), "Esc must return watched traffic to the type list first.");

    click(ui, frame, "W Edit watchlist");
    ui.key(21);
    type_keys(ui, "s2c:0x0a,c2s:0x34");
    ui.paste('3');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Watch Play IDs:") && !contains_line(screen_lines(frame), "[3 Watchlist]"), "Subsections must disappear while editing; pasted action keys remain input.");

    ui.key(127);
    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Watched types | 2/32"), "Applying a watchlist edit must update only its rule list.");

    ui.escape("\x1b[B");
    ui.render(80, 24);
    ui.key('r');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Watched types | 1/32") && !contains_line(screen_lines(frame), "c2s 0x34"), "Removing a watched row must target the mouse/keyboard selection.");

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        for (const unsigned char section : {'1', '2', '3'}) {
            ui.key(section);
            ui.refresh();

            const auto lines = screen_lines(ui.render(dimensions.first, dimensions.second));
            assert_layout(lines, dimensions.second, dimensions.first);

            require(
                contains_line(lines, "1 Live") &&
                contains_line(lines, "2 Hidden") &&
                contains_line(lines, "3 Watchlist"),
                "All subsection controls must remain visible at supported sizes."
            );
        }
    }

    ui.key('2');
    frame = ui.render(80, 24);
    click(ui, frame, "r Show selected");
    ui.key('1');
    ui.refresh();
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "1 c2s") && fixture.history.snapshot({}).entries.size() == 1, "Restoring a hidden rule must reveal its retained traffic without changing history.");

    ui.key('3');
    ui.key('c');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "No watched packet types."), "Clearing watches must leave a usable empty list.");

    ui.key('\r');
    ui.key('n');

    require(
        fixture.drafts.snapshot().empty() &&
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Type management and an empty watchlist must not create drafts or trigger network actions."
    );

    ui.back();
    ui.refresh();

    require(contains_line(screen_lines(ui.render(80, 24)), "[1 Live]"), "Esc from a type list must return to Live.");
}

void test_packet_catalog_workflow() {
    WorkspaceFixture fixture;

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

    require(contains_line(screen_lines(frame), "[4 Catalog]") && contains_line(screen_lines(frame), "Reference: 772"), "F1 must expose the selected session's protocol catalog by mouse.");

    click(ui, frame, "/ Search");
    type_keys(ui, "HELD_ITEM");
    ui.paste('4');
    ui.key(127);
    ui.escape(keys[1]);
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Catalog search:") && contains_line(screen_lines(frame), "Finish the edit"), "Catalog input must prevent workspace switches and treat pasted subsection keys as text.");

    ui.key('\r');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Play c2s 0x34 held_item_slot") && contains_line(screen_lines(frame), "Play s2c"), "Catalog search must be case-insensitive and preserve opposite-direction types.");

    click(ui, frame, "t Create template");
    frame = ui.render(80, 24);

    require(
        contains_line(screen_lines(frame), "[template]") &&
        fixture.drafts.find(1)->source_sequence == 0 &&
        fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{0}},
        "Template creation must create a labeled local draft with valid placeholder bytes and no invented source packet."
    );
    require(contains_line(screen_lines(frame), "Review its defaults") && fixture.sends == 0, "Template creation must explain placeholder values and send nothing.");

    ui.key('J');
    ui.key(21);
    type_keys(ui, "{\"slotId\":5}");
    ui.key(19);

    require(fixture.drafts.find(1)->packet.payload == vector<byte>{byte{0}, byte{5}} && fixture.sends == 0, "A catalog template must be editable through the existing JSON editor without sending.");

    ui.escape(keys[0]);
    ui.key('4');
    ui.key('n');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "[F2 Repeater]") && fixture.drafts.find(2)->source_sequence == 1, "Creating from retained history must find the requested type before snapshot limits, not reuse the last Live selection.");

    ui.escape(keys[0]);
    ui.key('4');
    ui.key('/');
    ui.key(21);
    type_keys(ui, "keep_alive");
    ui.key('\r');
    ui.key('n');

    require(contains_line(screen_lines(ui.render(80, 24)), "No retained example") && fixture.drafts.snapshot().size() == 2, "Missing retained examples must leave the catalog open without creating a blank packet.");

    ui.key('p');
    ui.key(21);
    type_keys(ui, "47");
    ui.key('\r');
    ui.key('n');
    ui.key('t');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "Reference: 47") && fixture.drafts.snapshot().size() == 2, "Browsing another protocol must not create drafts for the current session.");

    ui.key('p');
    ui.key(21);
    type_keys(ui, "999999");
    ui.key('\r');

    require(contains_line(screen_lines(ui.render(80, 24)), "Choose a supported protocol"), "Invalid catalog protocol input must keep the edit open and explain the error.");

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "Reference: 47"), "Cancelling invalid protocol input must preserve the reference protocol.");

    ui.key('P');
    ui.key('a');
    ui.key('s');
    ui.key('d');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "State: Handshake") && contains_line(screen_lines(frame), "Handshake c2s 0x0 handshake"), "Phase and direction filters must include known non-Play types.");

    ui.key('n');
    ui.key('t');

    require(fixture.drafts.snapshot().size() == 2, "Non-Play catalog types must remain reference-only.");

    ui.key('s');
    ui.key('d');

    require(contains_line(screen_lines(ui.render(80, 24)), "Status s2c 0x0 status_response"), "Direction and phase filtering must combine without mixing identical IDs.");

    ui.key('a');

    for (const auto& dimensions : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        frame = ui.render(dimensions.first, dimensions.second);
        assert_layout(screen_lines(frame), dimensions.second, dimensions.first);

        require(
            contains_line(screen_lines(frame), "4 Catalog") &&
            contains_line(screen_lines(frame), "/ Search") &&
            contains_line(screen_lines(frame), "t Create template"),
            "Catalog navigation and actions must remain visible at supported sizes."
        );
    }

    ui.key('/');
    type_keys(ui, "no_such_packet_type");
    ui.key('\r');
    ui.key('n');
    ui.key('t');

    require(contains_line(screen_lines(ui.render(80, 24)), "No packet types match") && fixture.drafts.snapshot().size() == 2, "Empty search results must not create drafts from a stale catalog selection.");

    ui.key('a');
    fixture.sessions.back().protocol = 999999;
    ui.refresh();

    require(contains_line(screen_lines(ui.render(80, 24)), "No catalog for this protocol."), "Unknown negotiated protocols must not fall back to protocol 772.");

    fixture.sessions.back().protocol = MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
    fixture.sessions.back().state = ProtocolState::Login;
    ui.refresh();
    ui.key('/');
    type_keys(ui, "held_item_slot");
    ui.key('\r');
    ui.key('t');

    require(fixture.drafts.snapshot().size() == 2, "A matching protocol in the wrong connection phase must not allow draft creation.");

    fixture.sessions.clear();
    ui.refresh();
    ui.key('t');
    ui.key('n');
    frame = ui.render(80, 24);

    require(contains_line(screen_lines(frame), "held_item_slot") && fixture.drafts.snapshot().size() == 2, "Catalog browsing must remain available offline while draft creation requires a session.");
    require(
        fixture.sends == 0 &&
        fixture.interception_commands == 0 &&
        fixture.script_runs == 0,
        "Catalog reference, filters and local drafts must never trigger network, interception or script actions."
    );

    ui.back();

    require(contains_line(screen_lines(ui.render(80, 24)), "[1 Live]"), "Esc from Catalog must return to Live.");
}

void test_small_terminal_and_row_selection() {
    WorkspaceFixture fixture;
    fixture.history.record(packet(2, 1));
    fixture.history.record(packet(3, 2));

    auto ui = fixture.workspace();

    ui.refresh();

    const auto compact_screen = screen_lines(ui.render(80, 24, 2));
    assert_layout(compact_screen, 22, 80);

    require(
        compact_screen.size() == 22 &&
        contains_line(compact_screen, "F7 Runs") &&
        contains_line(compact_screen, "n New draft"),
        "An 80x24 terminal must retain workspace navigation and actions below the two-row header."
    );

    const auto wide = ui.render(120, 30);

    require(screen_lines(wide).front().contains("F7 Runs"), "All nine tabs must fit one row in a 120-column terminal.");

    ui.mouse(mouse_at(wide, "1 c2s", 35));

    require(fixture.drafts.snapshot().empty(), "Hovering a packet row must only change its presentation.");

    click(ui, ui.render(120, 30), "1 c2s");

    const auto selected = ui.render(120, 30);

    require(contains_line(screen_lines(selected), "#1 | c2s"), "Clicking a packet row must inspect that exact original packet.");

    click(ui, selected, "n New draft");

    require(
        fixture.drafts.snapshot().size() == 1 &&
        fixture.drafts.find(1)->source_sequence == 1 &&
        fixture.sends == 0,
        "Draft creation must use the mouse-selected packet and send nothing."
    );
}

void test_packet_list_viewport() {
    WorkspaceFixture fixture;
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
        if (contains_line(screen_lines(frame), " " + std::to_string(sequence) + " c2s")) {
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
    require(contains_line(screen_lines(frame), "#" + std::to_string(middle) + " | c2s"), "Mouse selection must update packet details.");
    require(contains_line(screen_lines(frame), ">  " + label), "Mouse selection must highlight the selected packet.");

    fixture.history.record(packet(packet_count + 1, 0));
    ui.refresh();
    frame = ui.render(120, 30);

    require(mouse_at(frame, label, 0) == position, "New traffic must not move a paused packet viewport.");

    ui.mouse(mouse_at(frame, label, 65));
    frame = ui.render(120, 30);

    require(mouse_at(frame, label, 0) != position, "The mouse wheel must scroll the packet viewport.");
    require(contains_line(screen_lines(frame), "#" + std::to_string(middle) + " | c2s"), "Manual scrolling must preserve the selected packet and its details.");

    const auto bottom = visible.back() - 1;
    ui.navigate(static_cast<int>(middle - bottom));
    frame = ui.render(120, 30);

    const auto boundary = std::to_string(bottom) + " c2s";
    const auto before = mouse_at(frame, boundary, 0);
    ui.escape("\x1b[B");
    frame = ui.render(120, 30);

    const auto after = mouse_at(frame, std::to_string(bottom - 1) + " c2s", 0);

    require(after == before, "Keyboard navigation below the viewport must reveal the next packet at the bottom row.");
    require(contains_line(screen_lines(frame), "#" + std::to_string(bottom - 1) + " | c2s"), "Keyboard navigation must update packet details.");

    const auto top = visible.front() - 2;
    ui.navigate(static_cast<int>(bottom - 1) - static_cast<int>(top));
    frame = ui.render(120, 30);

    const auto top_position = mouse_at(frame, std::to_string(top) + " c2s", 0);
    ui.escape("\x1b[A");
    frame = ui.render(120, 30);

    require(mouse_at(frame, std::to_string(top + 1) + " c2s", 0) == top_position, "Keyboard navigation above the viewport must reveal the preceding packet at the top row.");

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

        if (contains_line(screen_lines(frame), " " + candidate)) {
            first_packet = mouse_at(frame, candidate, 0);
            break;
        }
    }
    require(!first_packet.empty(), "The packet viewport must contain a visible row for scrollbar interaction.");

    const auto track_click = thumb.substr(0, thumb.rfind(';') + 1) + first_packet.substr(first_packet.rfind(';') + 1);
    ui.mouse(track_click);
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "80 c2s") && contains_line(screen_lines(frame), "#" + std::to_string(top + 1) + " | c2s"), "Clicking the packet scrollbar must move the viewport without selecting a packet or resuming Follow Live.");

    ui.key(' ');
    ui.refresh();
    frame = ui.render(120, 30);

    require(contains_line(screen_lines(frame), "#81 | c2s"), "Follow Live must return to the newest packet.");
}

void test_packet_byte_mouse_navigation() {
    WorkspaceFixture fixture;
    fixture.history.record(packet(2, 5));

    auto ui = fixture.workspace();

    ui.refresh();
    ui.key('u');

    auto frame = ui.render(120, 40, 2);
    const auto byte_click = mouse_at("\n\n" + frame, "05]", 0);
    ui.mouse(byte_click, 2);
    frame = ui.render(120, 40, 2);

    require(contains_line(screen_lines(frame), "Payload offset 1") && contains_line(screen_lines(frame), "selected 1 of 1 B"), "Mouse byte selection must account for the application header and select the clicked payload byte.");

    fixture.history.record(packet(3, 9));
    ui.refresh();
    ui.key(m1tmc::TERMINAL_KEY_ESCAPE);
    frame = ui.render(120, 40);

    require(contains_line(screen_lines(frame), "#2 | c2s") && contains_line(screen_lines(frame), "View paused"), "Leaving byte inspection must preserve the selected occurrence and paused packet context while traffic continues.");

    ui.key(' ');
    ui.refresh();

    require(
        contains_line(screen_lines(ui.render(120, 40)), "#3 | c2s") &&
        fixture.sends == 0 &&
        fixture.drafts.snapshot().empty(),
        "Following live traffic must resume explicitly after byte inspection without creating or sending data."
    );
}

void test_packet_context_transfers() {
    for (const std::size_t width : {80, 120, 160}) {
        WorkspaceFixture fixture;
        fixture.history.record(packet(2, 2));
        fixture.history.record(packet(3, 3));

        auto ui = fixture.workspace();

        ui.refresh();

        auto frame = ui.render(width, 30);
        const auto position = mouse_at(frame, "3 c2s", 0);
        ui.mouse(mouse_at(frame, "2 c2s", 2));
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "Send to Repeater") && mouse_at(frame, "3 c2s", 0) == position, "Right-click must select the actual packet and preserve its viewport position.");

        click(ui, frame, "Send to Repeater");
        frame = ui.render(width, 30);

        require(
            contains_line(screen_lines(frame), "[F2 Repeater]") &&
            fixture.drafts.snapshot().size() == 1 &&
            fixture.sends == 0,
            "Context transfer must navigate to an unsent Repeater draft."
        );

        const auto draft = fixture.drafts.find(1);

        require(
            draft &&
            draft->source_sequence == 2 &&
            draft->packet.payload == vector<byte>{byte{0}, byte{2}} &&
            draft->context.direction == PacketDirection::ClientToServer &&
            draft->context.protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8,
            "Draft transfer must preserve the clicked packet's bytes and protocol identity."
        );
        require(fixture.drafts.edit(1, {byte{0}, byte{5}}).has_value(), "The draft must support an existing local edit before opening Actions.");

        ui.refresh();
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "[Fields]"), "Repeater Actions must expose existing item editing operations.");
        require(fixture.drafts.edit(1, {byte{0}, byte{6}}).has_value(), "A same-size concurrent draft edit must be representable.");

        ui.refresh();
        frame = ui.render(width, 30);

        require(!contains_line(screen_lines(frame), "[Fields]") && fixture.sends == 0, "Changing packet bytes must close Actions even when the draft row size remains unchanged.");

        ui.escape(keys[0]);
        frame = ui.render(width, 30);
        ui.mouse(mouse_at(frame, "1 c2s", 2));
        frame = ui.render(width, 30);
        click(ui, frame, "Intercept this type");
        frame = ui.render(width, 30);

        require(
            contains_line(screen_lines(frame), "[F3 Intercept]") &&
            contains_line(screen_lines(frame), "Prepared target: c2s 0x34") &&
            fixture.interception_commands == 0,
            "Intercept transfer must prepare the clicked type without arming."
        );

        ui.escape(keys[0]);
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        click(ui, frame, "[Pin]");
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "[Unpin]"), "Pin Actions must reflect the selected packet's current pin state.");

        click(ui, frame, "[Unpin]");
        ui.render(width, 30);
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);

        require(contains_line(screen_lines(frame), "Copy packet details"), "Shift+F10 must expose the same Actions without right-click support.");

        click(ui, frame, "Copy packet details");
        frame = ui.render(width, 30);

        require(
            frame.contains("\x1b]52;c;") &&
            frame.contains("\x07") &&
            contains_line(screen_lines(frame), "Terminal support required"),
            "Copy must issue a bounded OSC 52 request and report its terminal dependency honestly."
        );
        require(!ui.render(width, 30).contains("\x1b]52;c;"), "A clipboard request must be emitted only once.");

        ui.escape("\x1b[21;2~");
        ui.render(width, 30);
        fixture.sessions.back().protocol_generation++;
        ui.refresh();
        frame = ui.render(width, 30);

        require(!contains_line(screen_lines(frame), "Send to Repeater"), "A protocol-generation change must invalidate a packet context menu.");

        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);
        ui.key(27);

        require(!contains_line(screen_lines(ui.render(width, 30)), "Send to Repeater"), "Esc must dismiss Actions without leaving the packet list.");

        ui.escape("\x1b[21;2~");
        ui.render(width, 30);
        fixture.sessions.clear();
        ui.refresh();
        ui.escape("\x1b[21;2~");
        frame = ui.render(width, 30);

        require(
            !contains_line(screen_lines(frame), "Send to Repeater") &&
            fixture.sends == 0 &&
            fixture.interception_commands == 0,
            "Unavailable sessions must not expose executable packet transfers."
        );
    }
}

}
