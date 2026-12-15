// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/Program.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "ui/workspaces/CaptureBrowser.hpp"
#include "ui/workspaces/TuiTestResults.hpp"
#include "ui/workspaces/TuiConnection.hpp"
#include "ui/components/TuiDocumentEditor.hpp"
#include "ui/workspaces/TuiScripts.hpp"
#include "ui/TuiWorkspace.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::ProxyConnectionAccess;
using m1tmc::ProxyConnectionSnapshot;
using m1tmc::ProxySettings;
using m1tmc::read_packet_document;
using m1tmc::terminal_text;
using m1tmc::tui_character_at_column;
using m1tmc::tui_character_column;
using m1tmc::tui_next_character;
using m1tmc::tui_previous_character;
using m1tmc::tui_text_tail;
using m1tmc::TuiTestResults;
using m1tmc::TuiConnection;
using m1tmc::TuiDocumentEditor;
using m1tmc::TuiScripts;
using m1tmc::TuiTextCursor;
using m1tmc::TuiTextInput;
using m1tmc::TuiTextLines;
using m1tmc::valid_tui_utf8;
using m1tmc::wrap_terminal_lines;
using m1tmc::test::mouse_at;
using m1tmc::test::require;
using nlohmann::json;
using std::byte;
using std::expected;
using std::ifstream;
using std::istreambuf_iterator;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;
using std::filesystem::path;

void append(TuiTextInput& input, string& text, string_view value, size_t limit = 1024, TuiTextLines lines = TuiTextLines::Single) {
    for (const unsigned char character : value) {
        input.append(text, character, limit, lines);
    }
}

string file_text(const path& file) {
    ifstream stream(file, std::ios::binary);

    return string(istreambuf_iterator<char>(stream), istreambuf_iterator<char>());
}

struct Directory {
    path root;

    Directory() {
        root = m1tmc::test::temporary_directory("m1t-");
    }

    ~Directory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

void click_save(TuiConnection& connection) {
    const auto frame = connection.render(120, 40);
    auto pressed = mouse_at(frame, "Save settings", 0);
    auto released = pressed;
    released.back() = 'm';
    connection.escape(pressed);
    connection.escape(released);
}

template <typename Editor>
void check_multiline_editing(Editor& editor) {
    editor.key(m1tmc::TERMINAL_KEY_CLEAR);

    require(editor.render(24, 80).primary.caret == TuiTextCursor{0, 0}, "Clearing an editor must reset its caret.");

    m1tmc::test::paste_text(editor, string("abcdef\nx\nabcdef\n\né\t狐😀\n"));

    editor.place_cursor(0, 5);
    editor.escape("\x1bOB");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{1, 1}, "Down must clamp to a shorter line.");

    editor.escape("\x1b[B");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{2, 1}, "Down must use the reached column after a short line.");

    editor.escape("\x1bOA");
    editor.escape("\x1b[A");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{0, 1}, "Up must preserve a column that fits every line.");

    editor.place_cursor(4, 6);
    editor.escape("\x1b[A");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{3, 0}, "Up must land on an empty line.");

    editor.escape("\x1b[A");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{2, 0}, "Leaving an empty line must retain column zero.");

    editor.place_cursor(5, 0);
    editor.escape("\x1b[A");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{4, 0}, "Up must leave a trailing empty line.");

    editor.escape("\x1b[B");
    editor.escape("\x1b[B");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{5, 0}, "Down at the final empty line must stop.");

    editor.place_cursor(4, 6);
    editor.escape("\x1bOD");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{4, 4}, "Left must cross a complete wide character after a tab.");

    editor.escape("\x1bOC");
    editor.escape("\x1b[3~");

    require(editor.render(24, 80).primary.lines[4] == "é   狐", "Delete must remove a complete supplementary character.");

    editor.escape("\x1b[H");
    editor.escape("\x1b[C");
    editor.escape("\x1b[C");
    editor.key(m1tmc::TERMINAL_KEY_BACKSPACE);

    require(editor.render(24, 80).primary.lines[4] == "é狐", "Backspace must remove a tab without damaging adjacent UTF-8.");

    editor.key(m1tmc::TERMINAL_KEY_CLEAR);

    m1tmc::test::paste_text(editor, string("ab\ncd"));

    editor.place_cursor(0, 2);
    editor.escape("\x1b[C");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{1, 0}, "Right must cross a newline.");

    editor.escape("\x1b[D");

    require(editor.render(24, 80).primary.caret == TuiTextCursor{0, 2}, "Left must cross back to the preceding line end.");

    editor.escape("\x1b[3~");

    require(editor.render(24, 80).primary.lines == vector<string>{"abcd"}, "Delete at a line end must join the lines.");

    editor.paste('\n');

    require(editor.render(24, 80).primary.lines == vector<string>{"ab", "cd"}, "Inserting a newline must split the line at the caret.");

    editor.key(m1tmc::TERMINAL_KEY_BACKSPACE);

    require(editor.render(24, 80).primary.lines == vector<string>{"abcd"}, "Backspace at a line start must join the lines.");

    editor.key(m1tmc::TERMINAL_KEY_CLEAR);

    for (size_t row = 0; row < 30; ++row) {
        m1tmc::test::paste_text(editor, string(100, 'a') + "é狐😀\n");
    }

    editor.place_cursor(29, 105);

    auto page = editor.render(24, 79);
    m1tmc::TuiPageAreas areas;

    const auto screen = m1tmc::test::screen_lines(m1tmc::render_tui_page(page, 79, 24, &areas));

    require(
        page.primary.caret &&
        page.primary.caret->column < 79 &&
        page.primary.first_column > 0 &&
        areas.primary.first_row > 0,
        "A narrow editor must scroll horizontally and vertically to reveal the caret."
    );
    require(areas.primary.row_at(areas.primary.box.x_min, areas.primary.box.y_max) == 29 &&
                screen[areas.primary.box.y_max].contains("é狐😀"),
            "The selected Unicode line must remain visible after scrolling in a narrow terminal.");

    editor.place_cursor(0, 0);
    page = editor.render(24, 79);
    m1tmc::render_tui_page(page, 79, 24, &areas);

    require(page.primary.first_column == 0 && areas.primary.first_row == 0, "Returning to the first position must reveal the start of the buffer.");
}

void test_streaming_utf8_and_limits() {
    TuiTextInput input;
    string text;
    input.append(text, 0xc3, 16);

    require(
        text.empty() &&
        !input.ready() &&
        !input.failed(),
        "An incomplete character must stay out of the displayed buffer."
    );

    input.append(text, 0xa9, 16);
    append(input, text, "狐😀", 16);

    require(text == "é狐😀" && input.ready(), "Two-, three-, and four-byte UTF-8 characters must survive bytewise input.");

    input.backspace(text);

    require(text == "é狐" && valid_tui_utf8(text), "Backspace must remove all bytes of a supplementary character.");

    input.backspace(text);

    require(text == "é", "Backspace must remove a complete three-byte character.");

    input.append(text, 0xc3, 16);
    input.backspace(text);

    require(text == "é" && input.ready(), "Backspace must cancel an incomplete character before deleting existing text.");

    input.reset();
    text.clear();
    append(input, text, "a😀", 4);

    require(
        text == "a" &&
        input.failed() &&
        !input.ready(),
        "A byte limit must reject a whole character and block applying the truncated prefix."
    );

    input.backspace(text);

    require(!input.ready(), "Deleting after overflow must not silently approve a truncated paste.");

    input.reset();
    append(input, text, "é", 4);

    require(text == "é" && input.ready(), "Explicit reset must allow fresh input after overflow.");

    for (const string& invalid :
         {string("\x80"), string("\xc0\xaf"), string("\xe0\x80\xaf"), string("\xed\xa0\x80"), string("\xf4\x90\x80\x80"), string("\xc3x")}) {
        input.reset();
        text.clear();
        append(input, text, invalid);

        require(input.failed() && valid_tui_utf8(text), "Malformed UTF-8, surrogate code points, and overlong encodings must not enter the buffer.");
    }
}

void test_newlines_controls_and_display() {
    TuiTextInput input;
    string text;
    append(input, text, "a\r\nb\rc\nd\te", 1024, TuiTextLines::Multiple);

    require(text == "a\nb\nc\nd\te", "Multiline input must normalize CRLF once and preserve tabs and line structure.");

    input.reset();
    text.clear();
    append(input, text, "00\r\n05\tff", 1024, TuiTextLines::Whitespace);

    require(text == "00 05 ff", "Formatted hex and expressions must keep whitespace between pasted tokens.");
    require(m1tmc::parse_draft_hex("00\r\n05\tff") == vector<byte>{byte{0}, byte{5}, byte{0xff}}, "The Repeater hex parser must accept formatted clipboard bytes.");

    input.reset();
    text.clear();
    append(input, text, "café/狐.jsonl\r\n");
    append(input, text, string_view("\x03\x04\x08\x13\x15\x1b\x7f", 7));

    require(text == "café/狐.jsonl" && input.ready(), "Single-line paths must ignore pasted line endings and action controls.");
    require(terminal_text("é狐😀z", 5) == "é狐😀", "Clipping must count terminal cells without splitting Unicode characters.");
    require(terminal_text("é\x1b[2J\xc2\x9b", 20) == "é?[2J?", "Unicode display must keep terminal control sequences inert.");
    require(terminal_text("\xff", 20) == "?", "Invalid displayed bytes must remain harmless readable placeholders.");
    require(terminal_text(string(4 * 1024 * 1024, 'a'), 80) == string(80, 'a'), "Large editor lines must remain bounded at the visible terminal width.");

    const auto wrapped = wrap_terminal_lines("é狐😀z", 3);

    require(wrapped == vector<string>{"é狐", "😀z"}, "Wrapping must honor wide characters and terminal cell boundaries.");
    require(m1tmc::tui_input_prompt("X ", "abcdé狐😀", 0, 7) == "X _abcd", "Home must reveal the beginning of a long prompt.");
    require(m1tmc::tui_input_prompt("X ", "abcdé狐😀", 9, 7) == "X 狐_😀", "A cursor between wide characters must stay visible.");
    require(m1tmc::tui_input_prompt("X ", "abcdé狐😀", 13, 7) == "X 狐😀_", "End must expose the full trailing glyphs.");
    require(tui_text_tail("abé狐😀", 4) == "狐😀", "Long prompts must expose their tail without cutting a multibyte character.");
    require(tui_previous_character("é狐😀", 9) == 5 && tui_next_character("é狐😀", 2) == 5, "Cursor movement must use full UTF-8 character boundaries.");
    require(tui_character_at_column("é狐😀", 2) == 2 && tui_character_column("é狐😀", 5) == 3, "Vertical movement must land before a wide character when the target column is inside it.");
    require(m1tmc::tui_editor_line("é\t狐") == "é   狐" && tui_character_at_column("é\t狐", 4) == 3, "Tabs must display as indentation without changing the stored text or cursor boundaries.");
}

void test_document_unicode_editing() {
    const PacketContext context{772, ProtocolState::Play, PacketDirection::ServerToClient};
    const vector<byte> bytes{byte{8}, byte{0}, byte{1}, byte{'x'}};
    TuiDocumentEditor editor;
    editor.open({1, 7, context, {0x1c, bytes}, bytes});

    require(editor.editing, "A complete text document must open for editing.");

    editor.key(21);

    const string document = "{\r\n\t\"type\": \"string\",\r\n\t\"value\": \"é狐😀\"\r\n}";

    m1tmc::test::paste_text(editor, document);

    editor.paste(19);

    const auto result = editor.apply();

    require(result.has_value(), "Multiline Unicode documents must validate after paste.");

    const auto read = read_packet_document({0x1c, *result}, context, "reason");

    require(read && json::parse(read->text).at("value") == "é狐😀", "Applying a pasted document must retain the exact Unicode value on the wire.");

    editor.escape("\x1b[6~");
    editor.paste(0xc3);

    require(!editor.apply() && editor.apply().error().contains("Incomplete UTF-8"), "Applying a partial character must preserve the draft and keep a correctable error.");

    editor.key(8);

    require(editor.apply() == result, "Cancelling a partial character must restore the complete document.");

    editor.key(21);

    m1tmc::test::type_keys(editor, string("é狐😀"));

    editor.escape("\x1b[D");
    editor.escape("\x1b[3~");

    auto page = editor.render(24, 80);

    require(page.primary.lines.front() == "é狐" && page.primary.caret == TuiTextCursor{0, 3}, "Delete must remove a complete character without drawing a copyable caret into the text.");

    editor.key(8);
    page = editor.render(24, 80);

    require(page.primary.lines.front() == "é" && page.primary.caret == TuiTextCursor{0, 1}, "Backspace in a document must keep the remaining UTF-8 valid.");

    editor.key(21);

    m1tmc::test::paste_text(editor, string("é狐😀\nabc"));

    editor.escape("\x1b[A");
    page = editor.render(24, 80);

    require(page.primary.lines.front() == "é狐😀" && page.primary.caret == TuiTextCursor{0, 3}, "Up must preserve the visual column without entering a UTF-8 character.");

    editor.escape("\x1b[B");
    page = editor.render(24, 80);

    require(page.primary.lines[1] == "abc" && page.primary.caret == TuiTextCursor{1, 3}, "Down must use the same terminal column across Unicode and ASCII lines.");
}

void test_copyable_document_and_cursor_placement() {
    const PacketContext context{772, ProtocolState::Play, PacketDirection::ClientToServer};
    const vector<byte> bytes{byte{0}, byte{5}};
    TuiDocumentEditor editor;
    editor.open({1, 7, context, {0x34, bytes}, bytes});

    auto page = editor.render(24, 80);
    string copied;

    for (const auto& line : page.primary.lines) {
        copied += line + '\n';
    }

    require(json::parse(copied).at("slotId") == 5 && !copied.contains('|'), "The displayed document must be valid copyable JSON without line numbers or an inserted caret.");

    m1tmc::TuiPageAreas areas;

    const auto screen = m1tmc::test::screen_lines(m1tmc::render_tui_page(page, 79, 24, &areas));

    require(areas.primary.box.x_min == 0 && screen[areas.primary.box.y_min].front() == '{', "The JSON area must start at the left edge without a border or gutter in copied rows.");

    const auto line = page.primary.lines[1];
    const auto value_column = line.find('5');

    require(editor.place_cursor(1, value_column), "Click positioning must be available in an active document.");

    editor.escape("\x1b[3~");
    editor.key('6');

    require(editor.apply() == vector<byte>{byte{0}, byte{6}}, "Typing at a clicked position must change that value in the actual packet JSON.");

    editor.key(21);
    page = editor.render(24, 80);

    require(page.primary.lines == vector<string>{""} && page.primary.caret == TuiTextCursor{0, 0}, "An empty editor must retain an editable first line.");

    editor.key('\r');
    page = editor.render(24, 80);

    require(page.primary.lines == vector<string>{"", ""} && page.primary.caret == TuiTextCursor{1, 0}, "A trailing newline must expose its empty editable line.");

    editor.key(21);

    m1tmc::test::paste_text(editor, string("é\t狐😀\nlast"));

    editor.place_cursor(0, 5);
    page = editor.render(24, 80);

    require(page.primary.caret == TuiTextCursor{0, 4}, "Clicks inside a wide glyph must land at a complete character boundary after tab indentation.");

    editor.key('x');

    require(editor.render(24, 80).primary.lines.front() == "é   x狐😀", "Click placement must map visible tab spacing back into the original UTF-8 buffer.");

    editor.place_cursor(50, 0);
    page = editor.render(24, 80);

    require(page.primary.caret == TuiTextCursor{1, 4}, "Clicking below the last document line must place the caret at its end.");

    editor.key(21);

    const string long_line = string(150, 'a') + "é狐😀";

    m1tmc::test::paste_text(editor, long_line);
    page = editor.render(24, 80);

    require(
        page.primary.first_column > 0 &&
        page.primary.caret->column < 80 &&
        !page.primary.lines.front().starts_with("..."),
        "Horizontal scrolling must keep the caret visible without adding copyable ellipsis text."
    );

    const auto first_column = page.primary.first_column;
    editor.place_cursor(0, first_column + 2);
    page = editor.render(24, 80);

    require(page.primary.first_column == first_column && page.primary.caret->column == 2, "Clicking a visible column must keep the horizontal viewport stable.");

    page = editor.render(24, 20);

    require(page.primary.caret->column < 20, "Resizing must keep the caret inside the editor width.");

    editor.cancel();

    require(!editor.place_cursor(0, 0), "A closed editor must ignore old click positions.");
}

void test_copyable_script_and_cursor_placement() {
    Directory directory;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory.root;

    TuiScripts scripts(access);

    scripts.open(1);
    scripts.key('n');

    auto page = scripts.render(24, 80);

    require(page.primary.lines == vector<string>{""} && page.primary.caret == TuiTextCursor{0, 0}, "An empty script must expose a real caret without a printed line number or bar.");

    const string source = "# café 狐😀\nwait 1\n";

    m1tmc::test::paste_text(scripts, source);
    page = scripts.render(24, 80);

    require(page.primary.lines == vector<string>{"# café 狐😀", "wait 1", ""} && page.primary.caret == TuiTextCursor{2, 0}, "Script display must preserve all code lines and the editable trailing newline without a gutter.");

    m1tmc::TuiPageAreas areas;

    auto screen = m1tmc::test::screen_lines(m1tmc::render_tui_page(page, 79, 24, &areas));

    require(areas.primary.box.x_min == 0 && screen[areas.primary.box.y_min].starts_with("# café 狐😀"), "Copied script rows must start at the terminal edge without a border or line number.");
    require(scripts.place_cursor(1, 5), "An active script editor must support click positioning.");

    scripts.escape("\x1b[3~");
    scripts.key('2');
    page = scripts.render(24, 80);

    require(page.primary.lines[1] == "wait 2" && page.primary.caret == TuiTextCursor{1, 6}, "Mouse placement must edit the script character at the requested column.");

    scripts.key(19);
    page = scripts.render(24, 80);

    require(
        !page.primary.caret &&
        page.primary.text_area &&
        !scripts.place_cursor(0, 0),
        "A save-name prompt must hide the code caret and reject stale editor clicks."
    );

    m1tmc::test::paste_text(scripts, string("copyable"));

    scripts.key('\r');

    require(file_text(directory.root / "copyable.m1t") == "# café 狐😀\nwait 2\n", "Saving a mouse edit must preserve code bytes without a gutter or caret marker.");

    require(scripts.render(24, 80).primary.caret.has_value(), "Saving must retain editor focus.");

    scripts.key(m1tmc::TERMINAL_KEY_FINISH);
    page = scripts.render(24, 80);
    screen = m1tmc::test::screen_lines(m1tmc::render_tui_page(page, 79, 24, &areas));

    require(
        !page.primary.caret &&
        page.primary.text_area &&
        areas.primary.box.x_min == 0 &&
        screen[areas.primary.box.y_min].starts_with("# café 狐😀"),
        "The finished script view must remain borderless and copyable while hiding its edit caret."
    );

    scripts.key('e');
    scripts.key(21);

    m1tmc::test::paste_text(scripts, string("é\t狐😀\nlast"));

    scripts.place_cursor(0, 5);
    page = scripts.render(24, 80);

    require(page.primary.caret == TuiTextCursor{0, 4}, "Script clicks inside a wide glyph must map to a full UTF-8 boundary after tab indentation.");

    scripts.key('x');

    require(scripts.render(24, 80).primary.lines.front() == "é   x狐😀", "Script mouse edits must preserve the underlying Unicode and tab characters.");

    scripts.place_cursor(50, 0);

    require(scripts.render(24, 80).primary.caret == TuiTextCursor{1, 4}, "Clicks below the last script line must clamp to its end.");

    scripts.key(21);

    m1tmc::test::paste_text(scripts, string(150, 'a') + "é狐😀");
    page = scripts.render(24, 80);

    require(
        page.primary.first_column > 0 &&
        page.primary.caret->column < 80 &&
        !page.primary.lines.front().starts_with("..."),
        "Long script lines must scroll without adding copyable ellipses."
    );

    const auto first_column = page.primary.first_column;
    scripts.place_cursor(0, first_column + 2);
    page = scripts.render(24, 80);

    require(page.primary.first_column == first_column && page.primary.caret->column == 2, "A script click must preserve the horizontal viewport.");
    require(scripts.render(24, 20).primary.caret->column < 20, "Resizing a script editor must keep its caret in view.");

    scripts.key(18);
    scripts.key('y');
    page = scripts.render(24, 80);

    require(page.primary.first_column == 0 && page.primary.lines.front() == "# café 狐😀", "Restoring a saved script must reset horizontal scrolling.");

    scripts.close();

    require(!scripts.place_cursor(0, 0), "A closed script workspace must reject old editor clicks.");
}

void test_script_unicode_persistence_and_overflow() {
    Directory directory;
    unsigned runs = 0;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory.root / "scripts-é";
    access.run = [&runs](auto, auto, const auto&) {
        ++runs;

        return string("started");
    };
    TuiScripts scripts(access);

    scripts.open(1);
    scripts.key('n');

    const string source = "# café 狐😀\r\nwait 1\r\n";

    m1tmc::test::paste_text(scripts, source);

    scripts.paste(19);
    scripts.paste(5);
    scripts.paste(4);
    scripts.key(19);

    m1tmc::test::paste_text(scripts, string("unicode"));

    scripts.key('\r');

    const auto file = access.directory / "unicode.m1t";

    require(file_text(file) == "# café 狐😀\nwait 1\n" && runs == 0, "Saving must preserve Unicode, normalize CRLF once, and never run pasted shortcuts.");

    scripts.key('e');
    scripts.key(21);

    for (size_t index = 0; index <= m1tmc::MAXIMUM_PROGRAM_BYTES; ++index) {
        scripts.paste('a');
    }

    scripts.key(19);
    scripts.key('\r');

    require(file_text(file) == "# café 狐😀\nwait 1\n" && scripts.input_active(), "An oversized script paste must not replace an existing saved file with its truncated prefix.");

    scripts.cancel_input();
    scripts.key('e');
    scripts.key(18);
    scripts.key('y');
    scripts.key(19);
    scripts.key('\r');

    require(scripts.render(24, 80).primary.caret.has_value() && file_text(file) == "# café 狐😀\nwait 1\n", "Restoring and saving must recover from a rejected paste while retaining editor focus.");
}

void test_settings_unicode_and_guards() {
    unsigned saves = 0;
    unsigned starts = 0;
    ProxySettings saved;
    ProxyConnectionAccess access;
    access.snapshot = [] {
        return ProxyConnectionSnapshot{};
    };
    access.start = [&starts](const ProxySettings&) -> expected<void, string> {
        ++starts;

        return {};
    };
    access.save = [&saves, &saved](const ProxySettings& settings) -> expected<void, string> {
        ++saves;
        saved = settings;

        return {};
    };
    access.stop = [] {
    };
    TuiConnection connection(access);
    connection.configure();
    connection.key(21);

    m1tmc::test::type_keys(connection, string("café狐😀"));

    connection.key(127);

    m1tmc::test::paste_text(connection, string("-server\r\n"));

    connection.paste(19);
    connection.paste(4);
    click_save(connection);

    require(
        saves == 1 &&
        saved.server_address == "café狐-server" &&
        starts == 0 &&
        !connection.quit_requested(),
        "Settings must accept typed Unicode, delete whole characters, and keep pasted controls inert."
    );

    connection.configure();
    connection.key(21);

    for (size_t index = 0; index <= 4096; ++index) {
        connection.paste('a');
    }
    click_save(connection);

    require(saves == 1, "Settings save must reject an oversized paste instead of persisting its prefix.");

    connection.key(21);
    connection.paste(0xc3);
    click_save(connection);

    require(saves == 1, "Settings save must reject an incomplete UTF-8 character.");

    connection.key(21);

    m1tmc::test::paste_text(connection, string("localhost"));
    click_save(connection);

    require(saves == 2 && saved.server_address == "localhost", "Explicit clear must recover the field after rejected input.");
}

void test_single_line_cursor_editing() {
    string text = "é狐😀";
    size_t cursor = text.size();

    require(m1tmc::tui_edit_text(text, cursor, "\x1b[D") && cursor == string("é狐").size(), "Left must move across a complete UTF-8 character in a single-line field.");
    require(m1tmc::tui_edit_text(text, cursor, "\x1b[3~") && text == "é狐", "Delete must remove the complete character at the field cursor.");

    m1tmc::tui_edit_text(text, cursor, "\x1b[H");

    require(cursor == 0, "Home must move to the start of the field.");

    m1tmc::tui_edit_text(text, cursor, "\x1b[C");

    require(cursor == string("é").size(), "Right must preserve multibyte character boundaries.");

    m1tmc::tui_edit_text(text, cursor, "\x1b[F");

    require(cursor == text.size() && !m1tmc::tui_edit_text(text, cursor, "\x1b[B"), "End must move to the end; unrelated navigation must remain available to the workspace.");
}

void test_windows_line_endings() {
    string text = "abc\r\n\r\nx\nend";
    require(wrap_terminal_lines(text, 3) == vector<string>{"abc", "", "x", "end"}, "Windows newlines must not add control characters to the preview.");
    require(m1tmc::tui_text_position(text, 0, 40) == 3 && m1tmc::tui_text_position(text, 1, 40) == 5, "Clicks must stop before a complete line ending.");

    size_t cursor = 0;
    const auto key = [&](string_view sequence) {
        return m1tmc::tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);
    };
    require(key("\x1b[F") && cursor == 3, "End must place the caret before CRLF.");
    require(key("\x1b[C") && cursor == 5 && key("\x1b[D") && cursor == 3, "Move across both newline bytes together.");
    require(key("\x1b[B") && cursor == 5, "Down must stop at the empty line.");

    TuiTextInput input;
    input.backspace(text, cursor);
    require(text == "abc\r\nx\nend" && cursor == 3, "Backspace must remove one complete Windows newline.");
    require(key("\x1b[3~") && text == "abcx\nend", "Delete must remove both bytes without changing later Unix newlines.");
}

void test_multiline_cursor_keys() {
    const string source = "abc\n\né\t狐😀\n";

    for (const string_view sequence : {
        "\x1b[D",
        "\x1bOD",
        "\x1b[C",
        "\x1bOC",
        "\x1b[A",
        "\x1bOA",
        "\x1b[B",
        "\x1bOB",
        "\x1b[H",
        "\x1b[1~",
        "\x1bOH",
        "\x1b[F",
        "\x1b[4~",
        "\x1bOF",
        "\x1b[3~"
    }) {
        string text;
        size_t cursor = 0;

        require(
            m1tmc::tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple) &&
            text.empty() &&
            cursor == 0,
            "Every supported cursor key must be safe in an empty multiline buffer."
        );
    }

    for (const string_view sequence : {"\x1b[H", "\x1b[1~", "\x1bOH"}) {
        string text = source;
        size_t cursor = text.size() - 1;
        m1tmc::tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);

        require(cursor == 5 && text == source, "All Home encodings must move to the current line start without editing text.");
    }
    for (const string_view sequence : {"\x1b[F", "\x1b[4~", "\x1bOF"}) {
        string text = source;
        size_t cursor = 5;
        m1tmc::tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);

        require(cursor == text.size() - 1 && text == source, "All End encodings must stop before the current line's newline.");
    }

    string text = source;
    size_t cursor = 5;

    require(
        !m1tmc::tui_edit_text(text, cursor, "\x1b[5~", TuiTextLines::Multiple) &&
        cursor == 5 &&
        text == source,
        "Page navigation must remain owned by the workspace."
    );

    for (const string_view sequence : {"\x1b[1;2D", "\x1b[1;2C", "\x1b[1;2A", "\x1b[1;2B"}) {
        require(
            !m1tmc::tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple) &&
            cursor == 5 &&
            text == source,
            "Shift-arrow sequences must retain their existing unhandled behavior without creating an editor selection."
        );
    }
    require(m1tmc::tui_move_text_lines(source, 3, 20) == source.size() && m1tmc::tui_move_text_lines(source, source.size(), -20) == 0, "Moving beyond either end must stop at the boundary, including consecutive empty and trailing lines.");
    require(m1tmc::tui_move_text_lines("abcdef\nx\nabcdef", 5, 2) == 10, "A multi-line move must use each reached column, preserving the existing loss of column on short lines.");
}

void test_shared_multiline_editing() {
    const PacketContext context{772, ProtocolState::Play, PacketDirection::ClientToServer};
    const vector<byte> bytes{byte{0}, byte{5}};
    TuiDocumentEditor document;
    document.open({1, 7, context, {0x34, bytes}, bytes});
    check_multiline_editing(document);

    Directory directory;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory.root;

    TuiScripts scripts(access);

    scripts.open(1);
    scripts.key('n');
    check_multiline_editing(scripts);

    document.key(m1tmc::TERMINAL_KEY_CLEAR);
    scripts.key(m1tmc::TERMINAL_KEY_CLEAR);

    for (size_t row = 0; row < 25; ++row) {
        document.paste('x');
        document.paste('\n');
        scripts.paste('x');
        scripts.paste('\n');
    }

    document.place_cursor(0, 0);
    scripts.place_cursor(0, 0);
    document.escape("\x1b[6~");
    scripts.escape("\x1b[6~");

    require(
        document.render(24, 80).primary.caret == TuiTextCursor{25, 0} &&
        scripts.render(24, 80).primary.caret == TuiTextCursor{m1tmc::TERMINAL_PAGE_STEP, 0},
        "Document Page Down must jump to the end while script Page Down moves a fixed number of lines."
    );

    document.escape("\x1b[5~");
    scripts.escape("\x1b[5~");

    require(document.render(24, 80).primary.caret == TuiTextCursor{0, 0} && scripts.render(24, 80).primary.caret == TuiTextCursor{0, 0}, "Page Up must use each editor's existing navigation policy.");

    document.key(m1tmc::TERMINAL_KEY_CLEAR);
    scripts.key(m1tmc::TERMINAL_KEY_CLEAR);

    for (const unsigned char value : string("\tfoo")) {
        document.paste(value);
        scripts.paste(value);
    }

    document.key('\n');
    scripts.key('\n');

    require(document.render(24, 80).primary.caret == TuiTextCursor{1, 0} && scripts.render(24, 80).primary.caret == TuiTextCursor{1, 4}, "Typed Enter must retain script auto-indentation and plain document newline insertion.");
}

void test_unicode_paths_and_live_filters() {
    Directory directory;
    const auto unicode_directory = directory.root / "captures-é-狐😀";
    std::filesystem::create_directory(unicode_directory);

    TuiTestResults test_results;
    test_results.open();
    test_results.key('D');
    test_results.key(21);

    m1tmc::test::paste_text(test_results, unicode_directory.string());

    test_results.paste('\n');
    test_results.key('\r');

    require(!test_results.input_active() && test_results.render(24, 120).status.front().contains(unicode_directory.filename().string()), "Saved-run browsing must open Unicode paths without appending clipboard line endings.");

    test_results.key('i');

    require(test_results.render(24, 120).secondary.lines.front() == "Directory: " + unicode_directory.string(), "Technical details must preserve the exact Unicode directory after pasting.");

    m1tmc::TerminalLog logs;
    m1tmc::TuiWorkspace workspace({}, {}, {}, {}, {}, {}, logs);

    workspace.key('/');

    m1tmc::test::paste_text(workspace, string("café狐😀"));

    workspace.key(127);

    const auto frame = workspace.render(80, 24);

    require(frame.contains("café狐") && !frame.contains("😀"), "Live filter editing must display and remove whole Unicode characters.");

    workspace.key('\r');
    workspace.key('/');

    for (size_t index = 0; index < 65; ++index) {
        workspace.paste('x');
    }

    workspace.key('\r');

    require(workspace.render(80, 24).contains("Input exceeds"), "Live filter overflow must block applying a truncated filter.");

    const auto capture_file = directory.root / "empty.jsonl";
    std::ofstream(capture_file).close();
    m1tmc::CaptureIndex index(capture_file);

    require(index.open().has_value(), "An empty capture must open for input checks.");

    m1tmc::CaptureBrowser browser(index, {});

    browser.key('/');
    browser.paste(0x80);
    browser.key('\r');

    require(browser.render(80, 24).contains("Invalid UTF-8"), "Offline filters must distinguish malformed UTF-8 from length overflow.");
}

}

int main() {
    test_streaming_utf8_and_limits();
    test_newlines_controls_and_display();
    test_document_unicode_editing();
    test_copyable_document_and_cursor_placement();
    test_copyable_script_and_cursor_placement();
    test_script_unicode_persistence_and_overflow();
    test_settings_unicode_and_guards();
    test_single_line_cursor_editing();
    test_windows_line_endings();
    test_multiline_cursor_keys();
    test_shared_multiline_editing();
    test_unicode_paths_and_live_filters();
}
