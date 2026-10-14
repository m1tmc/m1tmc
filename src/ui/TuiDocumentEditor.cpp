#include "ui/TuiDocumentEditor.hpp"
#include "ui/TuiLayout.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/PacketJsonEditor.hpp"

#include <algorithm>
#include <sstream>
#include <iomanip>

namespace m1tmc {

using std::min;
using std::ostringstream;
using std::uint32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr size_t MAXIMUM_EDITOR_DOCUMENT_BYTES = 4 * 1024 * 1024;

size_t line_start(string_view text, size_t cursor) {
    if (cursor == 0) {
        return 0;
    }
    const auto newline = text.rfind('\n', cursor - 1);
    return newline == string_view::npos ? 0 : newline + 1;
}

void write_unicode_escape(ostringstream& output, uint32_t value) {
    output << "\\u" << std::hex << std::setfill('0') << std::setw(4) << value;
}

string editor_text(string_view input) {
    ostringstream output;
    for (size_t index = 0; index < input.size();) {
        const auto lead = static_cast<unsigned char>(input[index]);
        ++index;
        if (lead < 128) {
            output << static_cast<char>(lead);
            continue;
        }
        size_t extra = 3;
        if (lead < 224) {
            extra = 1;
        } else if (lead < 240) {
            extra = 2;
        }
        uint32_t value = lead & (0x7f >> extra);
        for (size_t part = 0; part < extra; ++part) {
            value = (value << 6) | (static_cast<unsigned char>(input[index]) & 63);
            ++index;
        }
        if (value <= 0xffff) {
            write_unicode_escape(output, value);
        } else {
            value -= 0x10000;
            write_unicode_escape(output, 0xd800 | (value >> 10));
            write_unicode_escape(output, 0xdc00 | (value & 1023));
        }
    }
    return output.str();
}

}

void TuiDocumentEditor::open(const PacketDraft& draft) {
    source = draft;
    path.clear();
    text.clear();
    original.clear();
    message.clear();
    paths.clear();
    details.clear();
    selected = 0;
    cursor = 0;
    active = true;
    editing = false;
    whole_packet = false;
    const auto choices = packet_document_paths(source.packet, source.context);
    if (choices) {
        paths = *choices;
    }
    if (choices && paths.size() <= 1) {
        load();
    } else if (choices) {
        message = "Choose a value to open in full.";
    } else {
        message = choices.error();
    }
    if (paths.empty() && !editing) {
        std::istringstream input(describe_packet_structure(decode_packet_structure(source.packet, source.context), source.packet.payload.size()));
        string line;
        while (std::getline(input, line)) {
            details.push_back(line);
        }
    }
}

void TuiDocumentEditor::load() {
    if (paths.empty()) {
        const auto document = read_packet_json(source.packet, source.context);
        if (!document) {
            message = document.error();
            return;
        }
        whole_packet = true;
        path = "packet";
        original = editor_text(*document);
        text = original;
        format = PacketDocumentFormat::Json;
        editing = true;
        cursor = 0;
        message = "Edit values; keep field names and array sizes. Ctrl+S applies locally; nothing is sent.";
        return;
    }
    path = paths[selected];
    const auto document = read_packet_document(source.packet, source.context, path);
    if (!document) {
        message = document.error();
        return;
    }
    original = editor_text(document->text);
    text = original;
    format = document->format;
    editing = true;
    cursor = 0;
    message = "Complete value loaded. Ctrl+S applies to the draft; nothing is sent.";
}

void TuiDocumentEditor::cancel() {
    active = false;
    editing = false;
    whole_packet = false;
    text.clear();
    original.clear();
    source = {};
    paths.clear();
    details.clear();
}

bool TuiDocumentEditor::matches(const PacketDraft& draft) const {
    return source.id == draft.id && source.packet.identifier == draft.packet.identifier && source.packet.payload == draft.packet.payload && source.context.protocol_version == draft.context.protocol_version && source.context.direction == draft.context.direction && source.context.state == draft.context.state;
}

void TuiDocumentEditor::insert(unsigned char value) {
    if (value == '\r') {
        value = '\n';
    }
    if (value != '\n' && value != '\t' && value < ' ') {
        return;
    }
    if (text.size() == MAXIMUM_EDITOR_DOCUMENT_BYTES) {
        message = "Document editor limit reached (4 MiB).";
        return;
    }
    text.insert(cursor, 1, static_cast<char>(value));
    ++cursor;
}

void TuiDocumentEditor::paste(unsigned char value) {
    if (!active) {
        return;
    }
    if (editing) {
        insert(value);
    }
}

void TuiDocumentEditor::key(unsigned char value) {
    if (!active) {
        return;
    }
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel();
        return;
    }
    if (!editing) {
        if (value == '\n' || value == '\r') {
            load();
        } else if (value == 'j' && selected + 1 < paths.size()) {
            ++selected;
        } else if (value == 'k' && selected) {
            --selected;
        }
        return;
    }
    if (value == TERMINAL_KEY_SAVE) {
        return;
    }
    if (value == TERMINAL_KEY_CLEAR) {
        text.clear();
        cursor = 0;
        message = "Buffer cleared. Draft unchanged.";
    } else if (value == TERMINAL_KEY_RELOAD) {
        text = original;
        cursor = 0;
        message = "Original document restored in the editor. Draft unchanged.";
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (cursor) {
            --cursor;
            text.erase(cursor, 1);
        }
    } else {
        insert(value);
    }
}

void TuiDocumentEditor::move_cursor_up() {
    const size_t begin = line_start(text, cursor);
    if (begin == 0) {
        return;
    }
    const auto previous = begin >= 2 ? text.rfind('\n', begin - 2) : string::npos;
    const size_t previous_start = previous == string::npos ? 0 : previous + 1;
    const size_t previous_length = begin - 1 - previous_start;
    const size_t column = cursor - begin;
    cursor = previous_start + min(column, previous_length);
}

void TuiDocumentEditor::move_cursor_down() {
    const auto end = text.find('\n', cursor);
    if (end == string::npos) {
        return;
    }
    const auto next = text.find('\n', end + 1);
    const size_t next_end = next == string::npos ? text.size() : next;
    const size_t next_length = next_end - end - 1;
    const size_t column = cursor - line_start(text, cursor);
    cursor = end + 1 + min(column, next_length);
}

void TuiDocumentEditor::escape(string_view sequence) {
    if (!active) {
        return;
    }
    if (!editing) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            key('k');
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            key('j');
        }
        return;
    }
    if (sequence == "\x1b[D" || sequence == "\x1bOD") {
        if (cursor > 0) {
            --cursor;
        }
    } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
        if (cursor < text.size()) {
            ++cursor;
        }
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        cursor = line_start(text, cursor);
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        const auto end = text.find('\n', cursor);
        cursor = end == string::npos ? text.size() : end;
    } else if (sequence == "\x1b[3~") {
        if (cursor < text.size()) {
            text.erase(cursor, 1);
        }
    } else if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        move_cursor_up();
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        move_cursor_down();
    } else if (sequence == "\x1b[5~") {
        cursor = 0;
    } else if (sequence == "\x1b[6~") {
        cursor = text.size();
    }
}

std::expected<vector<std::byte>, string> TuiDocumentEditor::apply() const {
    if (!active || !editing) {
        return std::unexpected("Open a document before applying edits.");
    }
    if (text == original) {
        return source.packet.payload;
    }
    if (whole_packet) {
        return edit_packet_json(source.packet, source.context, text);
    }
    return edit_packet_document(source.packet, source.context, path, text);
}

void TuiDocumentEditor::render_editor(TuiPage& page, size_t width) const {
    string displayed = text;
    displayed.insert(cursor, "|");
    std::istringstream input(displayed);
    string line;
    const auto position = static_cast<size_t>(std::count(text.begin(), text.begin() + cursor, '\n'));
    const auto column = cursor - line_start(text, cursor);
    constexpr size_t CURSOR_SCROLL_MARGIN = 12;
    const auto skip = column + CURSOR_SCROLL_MARGIN > width ? column + CURSOR_SCROLL_MARGIN - width : 0;
    size_t number = 1;
    while (std::getline(input, line)) {
        page.primary.lines.push_back(to_string(number++) + ' ' + (skip ? "..." : "") + line.substr(min(skip, line.size())));
    }
    page.primary.wrap = false;
    page.primary.selected = position;
    page.status.push_back(to_string(text.size()) + " bytes | " + (text == original ? "unchanged" : "edited") + " | line " + to_string(position + 1) + ", column " + to_string(column + 1));
}

TuiPage TuiDocumentEditor::render(size_t rows, size_t columns) const {
    TuiPage page;
    string kind = "Packet JSON";
    if (!whole_packet) {
        if (format == PacketDocumentFormat::Nbt) {
            kind = "NBT typed JSON";
        } else if (format == PacketDocumentFormat::Json) {
            kind = "JSON";
        } else {
            kind = "JSON quoted string";
        }
    }
    string title = paths.empty() ? "no document" : "choose value";
    if (editing) {
        title = path + " | " + kind;
    }
    page.title = "Document editor | draft " + to_string(source.id) + " | " + title;
    page.status.push_back(packet_name(source.packet, source.context) + " | " + (source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID " + to_string(source.packet.identifier) + " | protocol " + to_string(source.context.protocol_version) + " | " + to_string(source.packet.payload.size()) + " bytes");
    page.primary.title = "Document values";
    if (editing) {
        page.primary.title = kind + " | local edits";
        render_editor(page, columns > 2 ? columns - 2 : 1);
        page.shortcuts = {"Arrows/Home/End/Delete | Enter newline | Ctrl+U clear | Ctrl+R restore", "Ctrl+S validates and applies to draft | Esc cancels | Nothing sent"};
        page.actions = {{"Ctrl+S Apply", TERMINAL_KEY_SAVE}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (paths.empty()) {
        page.status.push_back("Packet JSON requires a fully decoded layout. NBT and text values open as complete documents.");
        page.primary.lines = details;
        page.shortcuts = {"Esc returns to the draft | Shift+E edits fields with path=value | e edits hex"};
        page.actions = {{"Esc Back", TERMINAL_KEY_ESCAPE}};
    } else {
        page.primary.lines = paths;
        page.primary.wrap = false;
        page.primary.selected = selected;
        page.shortcuts = {"Arrows or j/k select a value | Enter opens the complete document | Nothing sent"};
        page.actions = {{"Enter Open", '\r'}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
    }
    page.message = message;
    static_cast<void>(rows);
    return page;
}

}
