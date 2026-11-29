// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspaceTestSupport.hpp"
#include "ui/workspaces/TuiRepeater.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

namespace m1tmc::test::tui {

using m1tmc::test::render_test_page;

using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using std::byte;
using std::string;
using std::string_view;
using std::vector;

void test_document_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);

    vector<byte> bytes{byte{8}, byte{1}, byte{44}};
    bytes.insert(bytes.end(), 296, byte{'a'});

    for (const auto c : string("TAIL")) {
        bytes.push_back(static_cast<byte>(c));
    }

    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {0x1c, bytes}, false});

    const auto open = [&] {
        repeater.key('J');
    };
    const auto replace = [&](string_view value) {
        repeater.key(21);

        for (const unsigned char character : value) {
            repeater.paste_character(character);
        }
    };
    open();

    require(repeater.input_active(), "Document editing must be active after choosing a path.");

    repeater.escape("\x1b[6~");
    repeater.escape("\x1b[A");
    repeater.escape("\x1b[F");

    string screen;

    for (const auto& line : render_test_page(repeater.render(24, 100), 100, 24)) {
        screen += line + "\n";
    }

    require(screen.contains("TAIL"), "Long values must be fully loaded and reachable with the cursor.");

    repeater.key(19);

    require(
        !repeater.input_active() &&
        fixture.store.find(1)->packet.payload == bytes &&
        fixture.sent == 0,
        "Applying an untouched document must preserve bytes and send nothing."
    );

    open();
    replace("{\n  \"type\": \"string\",\n  \"value\": \"updated\"\n}");
    repeater.paste_character(19);

    require(fixture.store.find(1)->packet.payload == bytes, "Pasted control bytes must not apply a document.");

    repeater.key(19);

    require(
        !repeater.input_active() &&
        fixture.store.find(1)->packet.payload ==
        vector<byte>{byte{8}, byte{0}, byte{7}, byte{'u'}, byte{'p'}, byte{'d'}, byte{'a'}, byte{'t'}, byte{'e'}, byte{'d'}},
        "Multiline documents must validate and apply locally."
    );
    require(fixture.sent == 0, "A document apply must never invoke the send action.");

    const auto saved = fixture.store.find(1)->packet.payload;
    open();
    replace("{\"type\":\"byte\",\"value\":128}");
    repeater.key(19);

    require(repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Invalid document edits must keep the editor open and preserve the draft.");

    repeater.key(18);
    repeater.key(19);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Restoring the original editor value must recover from an invalid edit.");

    open();
    replace("{\"type\":\"string\",\"value\":\"cancelled\"}");
    repeater.key(27);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Escape must cancel without applying.");

    open();

    require(fixture.store.edit_field(1, "reason.value=\"external\"").has_value(), "External edit fixture must succeed.");

    repeater.refresh(1);
    repeater.key(19);

    require(repeater.input_active(), "A stale editor must not overwrite a changed draft.");

    repeater.refresh(2);
    repeater.key(19);

    require(!repeater.input_active() && fixture.sent == 0, "Session changes must cancel document editors.");
}

void test_document_unicode_display() {
    const string content = "{\"text\":\"\xc3\xa9\xf0\x9f\x98\x80\"}";
    vector<byte> bytes{static_cast<byte>(content.size())};

    for (unsigned char character : content) {
        bytes.push_back(static_cast<byte>(character));
    }
    m1tmc::TuiDocumentEditor editor;
    editor.open({1, 7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x2f, bytes}, bytes});

    require(editor.editing, "A single document must open directly without a path prompt.");

    string screen;

    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(screen.contains("é") && screen.contains("😀"), "Unicode values must remain readable as their original UTF-8 text in the terminal.");
    require(editor.apply() == bytes, "Displaying Unicode must not change an untouched document's wire bytes.");
}

void test_document_selection() {
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "playerlist_header");

    const vector<byte> bytes{byte{8}, byte{0}, byte{1}, byte{'h'}, byte{8}, byte{0}, byte{1}, byte{'f'}};
    m1tmc::TuiDocumentEditor editor;
    editor.open({1, 7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {id, bytes}, bytes});

    require(editor.active && !editor.editing, "Multiple whole documents must show a selection list.");

    string screen;

    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(
        screen.contains("header") &&
        screen.contains("footer") &&
        !screen.contains("Field path:"),
        "Document selection must list actual fields rather than request a typed path."
    );

    editor.escape("\x1b[B");
    editor.key('\r');

    require(editor.editing, "Choosing a document must open its complete value.");

    editor.key(21);

    for (const auto c : string("{\"type\":\"string\",\"value\":\"new footer\"}")) {
        editor.paste(c);
    }

    const auto result = editor.apply();

    require(result && std::equal(bytes.begin(), bytes.begin() + 4, result->begin()), "Editing one selected document must preserve the other document.");

    const auto footer =
        m1tmc::read_packet_document({id, *result}, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, "footer");

    require(footer && footer->text.contains("new footer"), "The selected footer must be the value that changes.");

    editor.open({2, 8, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{5}}}, {byte{0}, byte{5}}});

    require(editor.editing && editor.apply() == vector<byte>{byte{0}, byte{5}}, "Packets without NBT or text values must open their decoded fields as editable packet JSON.");

    screen.clear();

    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(
        screen.contains("held_item_slot | c2s | ID 52 | protocol 772") &&
        screen.contains("Packet JSON") &&
        screen.contains("\"slotId\": 5"),
        "The packet JSON editor must identify the packet and show its decoded values."
    );

    editor.key(27);

    require(!editor.active, "Escape must return from packet JSON without applying anything.");
}

void test_packet_json_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);

    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig");
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {id, bytes}, false});
    repeater.key('J');

    string screen;

    for (const auto& line : render_test_page(repeater.render(30, 120), 120, 30)) {
        screen += line;
    }

    require(
        repeater.input_active() &&
        screen.contains("Packet JSON") &&
        screen.contains("\"x\": 915") &&
        screen.contains("\"y\": 114") &&
        screen.contains("\"z\": 419"),
        "Shift+J must display the reported block_dig packet as a full JSON document."
    );

    const auto replace = [&](string_view value) {
        repeater.key(21);

        for (const unsigned char character : value) {
            repeater.paste_character(character);
        }
    };
    replace(R"({"status":0,"location":{"x":916,"y":115,"z":420},"face":1,"sequence":300})");
    repeater.paste_character(19);

    require(fixture.store.find(1)->packet.payload == bytes && fixture.sent == 0, "Pasted control bytes must not apply or send packet JSON.");

    repeater.key(19);

    const auto saved = fixture.store.find(1);

    require(
        saved &&
        !repeater.input_active() &&
        saved->packet.payload != bytes &&
        fixture.sent == 0,
        "Ctrl+S must apply all packet JSON edits to the draft without sending."
    );

    const auto inspected = m1tmc::describe_packet_structure(m1tmc::decode_packet_structure(saved->packet, saved->context), saved->packet.payload.size());

    require(
        inspected.contains("location.x: 916") &&
        inspected.contains("location.y: 115") &&
        inspected.contains("location.z: 420") &&
        inspected.contains("sequence: 300"),
        "A saved packet JSON draft must decode to every edited field."
    );

    repeater.key('J');
    replace(R"({"status":0,"location":{"x":33554432,"y":115,"z":420},"face":1,"sequence":300})");
    repeater.key(19);

    require(
        repeater.input_active() &&
        fixture.store.find(1)->packet.payload == saved->packet.payload &&
        fixture.sent == 0,
        "Invalid JSON coordinates must leave the editor open and the draft unchanged."
    );

    repeater.key(18);
    repeater.key(19);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved->packet.payload, "Ctrl+R must restore the loaded packet JSON after an invalid edit.");

    repeater.key('J');
    replace("{}");
    repeater.key(27);

    require(
        !repeater.input_active() &&
        fixture.store.find(1)->packet.payload == saved->packet.payload &&
        fixture.sent == 0,
        "Esc must cancel packet JSON edits without applying or sending."
    );

    repeater.key('J');

    require(fixture.store.edit_field(1, "face=2").has_value(), "External packet edit fixture must succeed.");

    repeater.refresh(1);
    repeater.key(19);

    require(
        repeater.input_active() &&
        fixture.store.find(1)->packet.payload != saved->packet.payload &&
        fixture.sent == 0,
        "A stale packet JSON editor must not overwrite an external draft update."
    );

    repeater.key(27);
    repeater.create({8, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{5}}}, false});
    repeater.key('J');
    replace(R"({"slotId":9})");
    repeater.key(19);

    require(repeater.input_active() && fixture.store.find(2)->packet.payload == vector<byte>{byte{0}, byte{5}}, "Packet JSON must retain existing semantic validation before updating the draft.");

    repeater.refresh(2);

    require(!repeater.input_active() && fixture.sent == 0, "Session changes must cancel packet JSON editors.");
}

void test_nested_document_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());

    repeater.refresh(1);
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "window_items");

    const vector<byte> bytes{byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{1}, byte{1}, byte{5}, byte{8}, byte{0}, byte{4}, byte{'t'}, byte{'e'}, byte{'s'},
                             byte{'t'}, byte{2}, byte{0}};
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {id, bytes}, false});
    repeater.key('J');

    string screen;

    for (const auto& line : render_test_page(repeater.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(
        screen.contains("NBT typed JSON") &&
        screen.contains("items[0].anonymous.components[0].data") &&
        screen.contains("test"),
        "Shift+J must automatically load an NBT document nested inside item components."
    );

    repeater.key(21);

    for (const unsigned char value : string("{\"type\":\"string\",\"value\":\"renamed item\"}")) {
        repeater.paste_character(value);
    }

    repeater.key(19);

    const auto draft = fixture.store.find(1);

    require(
        draft &&
        !repeater.input_active() &&
        fixture.sent == 0,
        "A nested document apply must save to the draft without sending."
    );

    const auto document = m1tmc::read_packet_document(draft->packet, draft->context, "items[0].anonymous.components[0].data");

    require(document && document->text.contains("renamed item"), "The nested item document must contain the applied text.");
}

}
