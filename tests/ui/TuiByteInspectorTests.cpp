// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspaceTestSupport.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "control/PacketInspection.hpp"

namespace m1tmc::test::tui {

using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_width;

using m1tmc::DraftWorkspaceSnapshot;
using m1tmc::PacketDirection;
using m1tmc::PacketHistoryEntry;
using m1tmc::ProtocolState;
using std::byte;
using std::expected;
using std::string;
using std::vector;

void test_byte_inspector() {
    using m1tmc::interpret_packet_bytes;
    vector<byte> bytes{byte{0x40}, byte{0x59}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}};

    require(contains_line(interpret_packet_bytes(bytes), "8B double=100"), "Known big-endian double must decode exactly.");

    std::reverse(bytes.begin(), bytes.end());

    require(contains_line(interpret_packet_bytes(bytes, true), "8B double=100"), "Little-endian double must decode exactly.");

    bytes = {byte{0x3f}, byte{0x80}, byte{0}, byte{0}};

    require(contains_line(interpret_packet_bytes(bytes), "4B float=1"), "Known float must decode.");

    bytes.assign(8, byte{0xff});

    auto values = interpret_packet_bytes(bytes);

    require(contains_line(values, "8B integer: unsigned=18446744073709551615 signed=-1"), "Integer interpretation must preserve all 64 bits.");
    require(contains_line(values, "2B integer: unsigned=65535 signed=-1"), "Short signed integers must be sign-extended.");
    require(contains_line(values, "VarInt: invalid"), "Overlong VarInt must be rejected.");

    bytes = {byte{0xac}, byte{0x02}};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: 300 (2B consumed)"), "VarInt must use continuation bits.");
    require(contains_line(interpret_packet_bytes(bytes, true), "VarInt: 300"), "Endian toggle must not change VarInt interpretation.");

    bytes = {byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: -1"), "Minecraft VarInt is signed without ZigZag.");

    bytes.back() = byte{0x10};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: invalid"), "VarInt overflow bits must be detected.");

    bytes.assign(10, byte{0xff});
    bytes.back() = byte{1};

    require(contains_line(interpret_packet_bytes(bytes), "VarLong: -1"), "VarLong must preserve signed 64-bit values.");

    bytes.back() = byte{2};

    require(contains_line(interpret_packet_bytes(bytes), "VarLong: invalid"), "VarLong overflow bits must be detected.");

    bytes = {byte{0x80}};

    require(contains_line(interpret_packet_bytes(bytes), "incomplete within selection"), "Truncated VarInt must not read outside selection.");
    require(!contains_line(interpret_packet_bytes(bytes), "2B integer"), "Fixed-width interpretations must require enough selected bytes.");
    require(contains_line(interpret_packet_bytes({}), "No bytes selected"), "Empty payloads must work.");

    bytes = {byte{0x1b}, byte{0x0a}, byte{0x41}, byte{0xff}};

    require(contains_line(interpret_packet_bytes(bytes), "ASCII (. = non-printable): ..A."), "ASCII previews must not emit control characters.");

    m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {99, vector<byte>(65536, byte{0})}, false};
    entry.packet.payload.back() = byte{0x41};
    m1tmc::TuiByteInspector inspector;

    require(inspector.open(1, entry, "sequence 9"), "Maximum retained payload must open.");

    entry.packet.payload.back() = byte{0};
    inspector.key('$');

    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.offset == 65535 && contains_line(screen, "selected 1/8"), "End navigation must clamp selection to payload boundary.");
    require(contains_line(screen, "[41]"), "Inspector must own a stable copy through the last payload byte.");

    inspector.key('l');

    require(inspector.offset == 65535, "Navigation must not cross the payload end.");

    inspector.key('0');
    inspector.key('h');

    require(inspector.offset == 0, "Navigation must not underflow.");

    inspector.key(']');

    require(inspector.offset == 256, "Page navigation must reach beyond old preview limit.");

    for (int index = 0; index < 100; ++index) {
        inspector.key('+');
    }

    require(inspector.length == 64, "Byte selection must be bounded.");

    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "ASCII") && contains_line(screen, "VarLong"), "Long selections must retain every interpretation in a small terminal.");

    for (size_t row = 4; row + 2 < screen.size(); ++row) {
        require(screen_width(screen[row]) <= 79, "Hex and interpretations must fit without silently clipping values.");
    }
    for (int index = 0; index < 100; ++index) {
        inspector.key('-');
    }

    require(inspector.length == 1, "Byte selection must remain nonzero.");

    inspector.key('t');

    require(inspector.little_endian, "Endian toggle must work.");

    const auto grid = inspector.render(24, 120);
    render_test_page(grid, 120, 24);

    require(grid.primary.lines.size() >= 2, "The fixture must expose consecutive byte rows.");

    const auto row_bytes = std::stoull(grid.primary.lines[1], nullptr, 16) - std::stoull(grid.primary.lines[0], nullptr, 16);
    const auto before = inspector.offset;
    inspector.key('j');

    require(inspector.offset == before + row_bytes, "Vertical cursor movement must follow rendered row width.");

    entry.packet.payload.clear();
    inspector.open(1, entry, "empty");
    inspector.key('$');
    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "No bytes selected"), "Empty inspection must render and navigate safely.");

    entry.packet.payload.resize(65537);

    require(!inspector.open(1, entry, "oversized"), "Inspector must enforce its snapshot memory limit.");

    inspector.close();

    require(!inspector.visible, "Close must release the snapshot view.");
}

void test_semantic_byte_inspector() {
    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig");

    const m1tmc::PacketHistoryEntry entry{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {id, bytes}, false};
    m1tmc::TuiByteInspector inspector;

    require(inspector.open(1, entry, "edited draft snapshot"), "A decoded draft snapshot must open in the semantic byte inspector.");
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Fields overlapping selection:"), "Byte selection must list actual decoded fields, separate from numeric guesses.");

    inspector.key('f');
    inspector.escape("\x1b[B");

    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        inspector.field_mode &&
        inspector.offset == 1 &&
        inspector.length == 4 &&
        contains_line(screen, "location.x = 915"),
        "Selecting X must move the byte selection to X's four covered bytes."
    );
    require(
        contains_line(screen, "{c0}") &&
        contains_line(screen, "@4=c0") &&
        contains_line(screen, "@4=[11]000000"),
        "Packed X must show its exact two-bit boundary mask and highlighted bits."
    );

    inspector.key('t');

    require(inspector.little_endian && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "@4=c0"), "Changing candidate endian must not change schema-defined field masks.");

    inspector.key('j');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        inspector.offset == 4 &&
        inspector.length == 4 &&
        contains_line(screen, "location.z = 419") &&
        contains_line(screen, "@4=3f") &&
        contains_line(screen, "@7=f0"),
        "Z must highlight both shared boundaries, including bytes shared with X and Y."
    );
    require(contains_line(screen, "@4=11[000000]") && contains_line(screen, "@7=[0011]0000"), "The visual bit groups must show Z's actual six-bit and four-bit ownership.");

    inspector.key('j');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        inspector.offset == 7 &&
        inspector.length == 2 &&
        contains_line(screen, "@7=0f") &&
        contains_line(screen, "[72]"),
        "Y must highlight four bits in its first byte and all bits in its second."
    );

    for (const auto& line : screen) {
        require(screen_width(line) <= 79, "Semantic inspection must fit a minimum-width terminal.");
    }

    inspector.escape("\x1b[F");

    require(inspector.offset == 10 && inspector.length == 1, "End in field mode must select the final field.");

    inspector.escape("\x1b[H");
    inspector.key('k');

    require(inspector.offset == 0 && inspector.length == 1, "Field navigation must clamp at the first field.");

    inspector.escape("\x1b[6~");

    require(inspector.offset == 10, "Field page navigation must clamp at the last field.");

    inspector.key('f');
    inspector.key('0');

    for (int index = 0; index < 4; ++index) {
        inspector.key('l');
    }
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        !inspector.field_mode &&
        inspector.offset == 4 &&
        contains_line(screen, "Fields overlapping selection: 2") &&
        contains_line(screen, "location.x = 915") &&
        contains_line(screen, "location.z = 419"),
        "Selecting a shared byte must show both X and Z."
    );

    inspector.key('n');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.z"), "Overlap navigation must expose another field without moving the bytes.");

    inspector.key('p');
    inspector.key('f');

    require(
        inspector.field_mode &&
        inspector.offset == 1 &&
        inspector.length == 4,
        "The chosen byte overlap must become the field selected by f."
    );

    inspector.key('i');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "Candidate interpretations") && contains_line(screen, "VarInt:"), "Numeric candidates must remain available explicitly.");

    inspector.key('i');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.x"), "Leaving candidate interpretations must restore the semantic field panel.");

    inspector.key('+');

    require(!inspector.field_mode && inspector.length == 5, "Changing byte selection length must leave field mode.");
    require(entry.packet.payload == bytes, "Semantic inspection and navigation must never edit the packet snapshot.");

    inspector.open(1, {10, entry.context, {32767, bytes}, false}, "unknown");
    inspector.key('f');

    require(
        !inspector.field_mode &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "No decoded field") &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Layout: unknown"),
        "Unknown packets must retain raw byte inspection without fabricated semantic fields."
    );

    inspector.open(1, {11, entry.context, {id, {byte{0}, byte{1}}}, false}, "malformed");
    inspector.key('$');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "Layout: malformed") && contains_line(screen, "No decoded field"), "Undecoded suffix bytes must not inherit fields from a malformed prefix.");

    inspector.close();

    require(!inspector.visible && !inspector.field_mode, "Closing the view must clear semantic selection state.");
}

void test_draft_byte_inspector() {
    DraftFixture fixture;
    const m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};

    const auto id = fixture.store.create(entry);

    require(id.has_value(), "A held-slot draft must be available for byte editing.");

    m1tmc::TuiByteInspector inspector;
    inspector.open(1, entry, "live snapshot");
    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Read-only snapshot"), "Live byte inspection must require a draft before editing.");

    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('f');
    inspector.key('E');
    inspector.escape("\x1b[H");

    for (int index = 0; index < 3; ++index) {
        inspector.escape("\x1b[C");
    }

    inspector.escape("\x1b[3~");
    inspector.key('5');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Hex: 0005|"), "Selected hex must support cursor movement and Delete.");

    inspector.key(18);

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Hex: 0000|"), "Ctrl+R must restore the selection without changing the draft.");

    inspector.key(21);

    for (const auto value : string("00 05\r\n")) {
        inspector.paste_character(value);
    }

    inspector.paste_character(19);
    inspector.paste_character(4);

    require(
        inspector.input_active() &&
        fixture.store.find(*id)->packet.payload == entry.packet.payload &&
        fixture.sent == 0,
        "Pasted newlines and control keys must neither save nor send."
    );

    inspector.key('\r');

    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        !inspector.input_active() &&
        fixture.store.find(*id)->packet.payload == vector<byte>{byte{0}, byte{5}} &&
        contains_line(screen, "slotId = 5"),
        "Saving selected hex must refresh the actual decoded field value."
    );
    require(fixture.store.find(*id)->original_payload == entry.packet.payload && fixture.sent == 0, "Byte editing must preserve the original and never send.");

    inspector.key('c');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        contains_line(screen, "O ") &&
        contains_line(screen, "| E ") &&
        contains_line(screen, "*[05]") &&
        contains_line(screen, "1 changed"),
        "Comparison must display original and edited bytes with differing offsets marked."
    );

    for (const auto& line : screen) {
        require(screen_width(line) <= 79, "Original and edited byte columns must fit an 80-column terminal.");
    }

    inspector.key('E');
    inspector.key(21);

    for (const auto value : string("0009")) {
        inspector.key(value);
    }

    inspector.key(19);

    require(
        inspector.input_active() &&
        fixture.store.find(*id)->packet.payload.back() == byte{5} &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Known packet payload failed validation"),
        "Rejected known-packet bytes must leave the edit open and preserve the draft."
    );

    inspector.key(27);

    require(!inspector.input_active() && inspector.visible, "Esc must cancel selected-byte input without closing inspection.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('0');
    inspector.key('\r');

    require(inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "complete hexadecimal byte pairs"), "Odd hex input must be rejected without saving.");
    require(fixture.store.edit(*id, {byte{0}, byte{6}}).has_value(), "An external draft edit must succeed in the fixture.");

    inspector.key(21);

    for (const auto value : string("0007")) {
        inspector.key(value);
    }

    inspector.key('\r');

    require(fixture.store.find(*id)->packet.payload.back() == byte{6} && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft changed"), "A stale byte editor must not overwrite an external draft edit.");

    inspector.close();
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('E');

    require(fixture.store.erase(*id), "The fixture draft must be deleted.");

    inspector.key('\r');

    require(inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft deleted or session closed"), "A deleted draft must reject saving and retain the pending text until cancellation.");

    inspector.close();

    require(
        !inspector.visible &&
        !inspector.input_active() &&
        fixture.sent == 0,
        "Closing byte inspection must discard input and never send."
    );
}

void test_packed_byte_edits() {
    DraftFixture fixture;
    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    const m1tmc::PacketHistoryEntry entry{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {40, bytes}, false};
    const auto id = fixture.store.create(entry);

    require(id.has_value(), "Packed-coordinate draft must be created.");

    m1tmc::TuiByteInspector inspector;
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('f');
    inspector.key('j');
    inspector.key('E');
    inspector.key(21);

    for (const auto value : string("ffffffff")) {
        inspector.key(value);
    }

    inspector.key('\r');

    auto edited = fixture.store.find(*id)->packet.payload;

    require(
        edited[1] == byte{0xff} &&
        edited[2] == byte{0xff} &&
        edited[3] == byte{0xff} &&
        edited[4] == byte{0xc0} &&
        edited[7] == byte{0x30} &&
        edited[8] == byte{0x72},
        "Packed X replacement must merge its mask and preserve both neighboring coordinates."
    );
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: -1"), "Packed field values must decode after byte edits.");

    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 419"), "Editing X must preserve Z.");

    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 114"), "Editing X must preserve Y.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('0');
    inspector.key('0');
    inspector.key('\r');

    require(
        inspector.input_active() &&
        fixture.store.find(*id)->packet.payload == edited &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Packed fields keep their byte width"),
        "Packed replacement must reject a different byte width."
    );

    inspector.key(27);
    inspector.key('0');
    inspector.key('E');
    inspector.key(21);

    for (const auto value : string("ac02")) {
        inspector.key(value);
    }

    inspector.key('\r');

    require(
        !inspector.input_active() &&
        inspector.offset == 0 &&
        inspector.length == 2 &&
        fixture.store.find(*id)->packet.payload.size() == 12,
        "A field VarInt replacement may grow and must update its selection."
    );

    inspector.key('j');

    require(
        inspector.offset == 2 &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.x") &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "@2+4"),
        "Variable-length prefix edits must remap all subsequent field offsets."
    );

    inspector.key('$');
    inspector.key('E');
    inspector.key(21);

    for (const auto value : string("ac02")) {
        inspector.key(value);
    }

    inspector.key(19);

    require(
        !inspector.input_active() &&
        inspector.offset == 11 &&
        inspector.length == 2 &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 300"),
        "A trailing VarInt edit must grow without using stale ranges."
    );

    inspector.key('c');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "*--"), "Comparison must show positions added beyond the original payload.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('8');
    inspector.key('0');
    inspector.key('\r');

    require(
        inspector.input_active() &&
        fixture.store.find(*id)->packet.payload.size() == 13 &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Edit changes the field layout"),
        "Malformed field encodings must be rejected before changing a draft."
    );
    require(
        entry.packet.payload == bytes &&
        fixture.store.find(*id)->original_payload == bytes &&
        fixture.sent == 0,
        "Packed and variable-length editing must preserve snapshots and original bytes without sending."
    );
}

void test_direct_hex_grid() {
    for (const size_t columns : {80, 120, 160}) {
        DraftFixture fixture;
        PacketHistoryEntry source{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {32767, vector<byte>(96, byte{0x41})}, false};
        const auto id = *fixture.store.create(source);
        m1tmc::TuiByteInspector inspector;
        inspector.open_draft(1, *fixture.store.find(id), fixture.access());
        inspector.offset = 48;
        inspector.key('e');

        auto page = inspector.render(30, columns);

        require(page.prompt.empty() && page.primary.caret.has_value(), "Direct editing must place a cursor in the grid without a payload text prompt.");

        m1tmc::TuiPageAreas areas;
        m1tmc::render_tui_page(page, columns, 30, &areas);

        const auto first_line = page.primary.lines.front().substr(0, 8);

        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(page.primary.caret->column), areas.primary.box.y_min), "Mouse editing must allow selecting a different visible row.");
        require(inspector.render(30, columns).primary.lines.front().substr(0, 8) == first_line, "Clicking a visible middle row must not scroll the grid.");

        inspector.offset = 48;
        page = inspector.render(30, columns);
        m1tmc::render_tui_page(page, columns, 30, &areas);

        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(page.primary.caret->column) + 1, areas.primary.box.y_min + static_cast<int>(page.primary.caret->row)), "Mouse positioning must work while editing a grid.");

        inspector.key('2');

        require(contains_line(inspector.render(30, columns).primary.lines, "42") && inspector.offset == 49, "Clicking a low nibble must preserve the high nibble and advance to the next byte.");
        require(inspector.render(30, columns).primary.lines.front().substr(0, 8) == first_line, "Selecting a visible grid byte must preserve its viewport.");

        const auto before_scroll = inspector.offset;

        require(inspector.scroll_bytes(-1) && inspector.offset == before_scroll, "Wheel scrolling must preserve the byte cursor.");

        inspector.render(30, columns);
        inspector.escape("\x1b[C");

        require(inspector.render(30, columns).primary.caret.has_value(), "Keyboard navigation must reveal the cursor after manual scrolling.");

        inspector.key(27);
        inspector.offset = 48;
        inspector.key('e');
        inspector.key('5');
        inspector.key('a');
        page = inspector.render(30, columns);

        require(
            contains_line(render_test_page(page, columns, 30), "UNSAVED local bytes") &&
            contains_line(page.primary.lines, "5a") &&
            contains_line(page.primary.lines, "Z"),
            "Hex and ASCII must immediately display the same unsaved byte."
        );
        require(fixture.store.find(id)->packet.payload == source.packet.payload, "Typing must not update the draft before local Apply.");

        inspector.escape("\x1b[D");
        inspector.key('b');
        inspector.key(19);

        auto expected = source.packet.payload;
        expected[48] = byte{0x5b};

        require(fixture.store.find(id)->packet.payload == expected && fixture.sent == 0, "Nibble edits must preserve the neighboring nibble and every unrelated byte.");

        inspector.key('e');
        inspector.offset = 20;
        inspector.length = 2;

        for (const auto value : string("123")) {
            inspector.paste_character(value);
        }

        inspector.finish_paste();
        inspector.key(19);

        require(inspector.input_active() && fixture.store.find(id)->packet.payload == expected, "Odd hex paste must be atomic and must block Apply until corrected.");

        inspector.key(21);

        for (const auto value : string("00 zz")) {
            inspector.paste_character(value);
        }

        inspector.finish_paste();

        require(contains_line(render_test_page(inspector.render(30, columns), columns, 30), "Paste rejected"), "Malformed paste must remain visible and recoverable.");

        inspector.key(21);

        for (const auto value : string("00 ff")) {
            inspector.paste_character(value);
        }

        inspector.finish_paste();
        inspector.key(19);
        expected[20] = byte{0};
        expected[21] = byte{0xff};

        require(fixture.store.find(id)->packet.payload == expected, "A range paste must replace exactly the selected bytes.");

        inspector.key('e');
        inspector.escape("\x1b[2~");
        inspector.key('c');
        inspector.key('d');
        inspector.key(19);
        expected.insert(expected.begin() + 22, byte{0xcd});

        require(fixture.store.find(id)->packet.payload == expected, "Insert must add a complete byte only when explicitly enabled.");

        inspector.offset = 22;
        inspector.key('e');
        inspector.escape("\x1b[3~");
        inspector.key(19);
        expected.erase(expected.begin() + 22);

        require(fixture.store.find(id)->packet.payload == expected, "Delete must remove the selected byte without changing its neighbors.");

        inspector.key('e');
        inspector.key('0');
        inspector.key(18);
        inspector.key(27);

        require(fixture.store.find(id)->packet.payload == expected && fixture.sent == 0, "Undo and Cancel must preserve the saved draft without sending.");

        inspector.key('e');

        require(fixture.store.reset(id).has_value(), "The external reset fixture must succeed.");

        inspector.refresh();

        require(!inspector.visible && !inspector.input_active(), "An external reset must discard a stale grid edit.");

        source.packet.payload.clear();

        const auto empty_id = *fixture.store.create(source);
        inspector.open_draft(1, *fixture.store.find(empty_id), fixture.access());
        inspector.key('e');
        inspector.key('f');
        inspector.key('f');

        require(contains_line(render_test_page(inspector.render(30, columns), columns, 30), "End of payload"), "Overwrite must never grow even an empty payload.");

        inspector.escape("\x1b[2~");
        inspector.key('f');
        inspector.key('f');
        inspector.key(19);

        require(fixture.store.find(empty_id)->packet.payload == vector<byte>{byte{0xff}}, "Explicit insertion must support empty payloads.");
    }
}

void test_raw_byte_edits() {
    DraftFixture fixture;
    const m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {32767, {byte{1}, byte{2}, byte{3}}}, false};

    const auto id = fixture.store.create(entry);

    require(id.has_value(), "Opaque packets must support raw drafts.");

    m1tmc::TuiByteInspector inspector;
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('E');
    inspector.key(21);
    inspector.key('\r');

    require(!inspector.input_active() && fixture.store.find(*id)->packet.payload.empty(), "Clearing selected raw bytes must support an empty opaque payload.");

    inspector.key('c');
    inspector.key('$');

    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(
        inspector.offset == 2 &&
        contains_line(screen, "* -- ") &&
        contains_line(screen, "3 changed"),
        "Removed trailing bytes must remain navigable in original/edited comparison."
    );

    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Removed bytes have no editable range"), "A removed original position must not be reused as an invalid edited offset.");

    inspector.key('0');
    inspector.key('E');
    inspector.key('f');
    inspector.key('f');
    inspector.key('\r');

    require(fixture.store.find(*id)->packet.payload == vector<byte>{byte{0xff}}, "Empty raw drafts must allow insertion of selected bytes.");
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Layout: unknown"), "Opaque edits must not claim semantic decoding.");

    auto unavailable = fixture.access();
    unavailable.snapshot = [](auto) {
        return m1tmc::DraftWorkspaceSnapshot{};
    };
    inspector.open_draft(2, *fixture.store.find(*id), unavailable);
    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft deleted or session closed"), "A closed session must not open a selected-byte editor.");

    auto large = entry;
    large.packet.payload.assign(65536, byte{0});

    const auto large_id = fixture.store.create(large);

    require(large_id.has_value(), "The largest supported draft must be created.");

    inspector.open_draft(1, *fixture.store.find(*large_id), fixture.access());
    inspector.length = 1;
    inspector.key('E');
    inspector.key(21);

    for (const auto value : string("0001")) {
        inspector.key(value);
    }

    inspector.key('\r');

    require(
        inspector.input_active() &&
        fixture.store.find(*large_id)->packet.payload.size() == 65536 &&
        contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Edited draft exceeds 64 KiB"),
        "A selected-byte splice must enforce the total draft size limit before saving."
    );
    require(fixture.sent == 0, "Raw, missing-session and size-limit paths must never send.");
}

}
