#include "ui/TuiDocumentEditor.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/PacketJsonEditor.hpp"

#include <algorithm>
#include <sstream>
#include <iomanip>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

string editor_text(string_view input) {
    std::ostringstream output;
    const auto unit = [&](std::uint32_t value) { output << "\\u" << std::hex << std::setfill('0') << std::setw(4) << value; };
    for (size_t index = 0; index < input.size();) {
        const auto lead = static_cast<unsigned char>(input[index++]);
        if (lead < 128) { output << static_cast<char>(lead); continue; }
        const size_t extra = lead < 224 ? 1 : lead < 240 ? 2 : 3;
        std::uint32_t value = lead & (0x7f >> extra);
        for (size_t part = 0; part < extra; ++part) value = (value << 6) | (static_cast<unsigned char>(input[index++]) & 63);
        if (value <= 0xffff) unit(value);
        else { value -= 0x10000; unit(0xd800 | (value >> 10)); unit(0xdc00 | (value & 1023)); }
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
    if (choices) paths = *choices;
    if (choices && paths.size() <= 1) load();
    else if (choices) message = "Choose a value to open in full.";
    else message = choices.error();
    if (paths.empty() && !editing) {
        std::istringstream input(describe_packet_structure(decode_packet_structure(source.packet, source.context), source.packet.payload.size()));
        string line;
        while (std::getline(input, line)) details.push_back(line);
    }
}

void TuiDocumentEditor::load() {
    if (paths.empty()) {
        const auto document = read_packet_json(source.packet, source.context);
        if (!document) { message = document.error(); return; }
        whole_packet = true;
        path = "packet";
        text = original = editor_text(*document);
        format = PacketDocumentFormat::Json;
        editing = true;
        cursor = 0;
        message = "Edit values; keep field names and array sizes. Ctrl+S applies locally; nothing is sent.";
        return;
    }
    path = paths[selected];
    const auto document = read_packet_document(source.packet, source.context, path);
    if (!document) { message = document.error(); return; }
    text = original = editor_text(document->text);
    format = document->format;
    editing = true;
    cursor = 0;
    message = "Complete value loaded. Ctrl+S applies to the draft; nothing is sent.";
}

void TuiDocumentEditor::cancel() {
    active = editing = false;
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
    if (value == '\r') value = '\n';
    if (value != '\n' && value != '\t' && value < 32) return;
    if (text.size() == 4194304) { message = "Document editor limit reached (4 MiB)."; return; }
    text.insert(cursor++, 1, static_cast<char>(value));
}

void TuiDocumentEditor::paste(unsigned char value) {
    if (!active) return;
    if (editing) insert(value);
}

void TuiDocumentEditor::key(unsigned char value) {
    if (!active) return;
    if (value == 27) { cancel(); return; }
    if (!editing) {
        if (value == '\n' || value == '\r') load();
        else if (value == 'j' && selected + 1 < paths.size()) ++selected;
        else if (value == 'k' && selected) --selected;
        return;
    }
    if (value == 19) return;
    if (value == 21) { text.clear(); cursor = 0; message = "Buffer cleared. Draft unchanged."; }
    else if (value == 18) { text = original; cursor = 0; message = "Original document restored in the editor. Draft unchanged."; }
    else if (value == 127 || value == 8) { if (cursor) text.erase(--cursor, 1); }
    else insert(value);
}

void TuiDocumentEditor::escape(string_view sequence) {
    if (!active) return;
    if (!editing) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") key('k');
        else if (sequence == "\x1b[B" || sequence == "\x1bOB") key('j');
        return;
    }
    const auto begin = cursor == 0 || text.rfind('\n', cursor - 1) == string::npos ? 0 : text.rfind('\n', cursor - 1) + 1;
    const auto end = text.find('\n', cursor);
    if (sequence == "\x1b[D" || sequence == "\x1bOD") { if (cursor) --cursor; }
    else if (sequence == "\x1b[C" || sequence == "\x1bOC") { if (cursor < text.size()) ++cursor; }
    else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") cursor = begin;
    else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") cursor = end == string::npos ? text.size() : end;
    else if (sequence == "\x1b[3~") { if (cursor < text.size()) text.erase(cursor, 1); }
    else if ((sequence == "\x1b[A" || sequence == "\x1bOA") && begin) {
        const auto previous = begin >= 2 ? text.rfind('\n', begin - 2) : string::npos;
        const auto start = previous == string::npos ? 0 : previous + 1;
        cursor = start + min(cursor - begin, begin - 1 - start);
    } else if ((sequence == "\x1b[B" || sequence == "\x1bOB") && end != string::npos) {
        const auto next = text.find('\n', end + 1);
        cursor = end + 1 + min(cursor - begin, (next == string::npos ? text.size() : next) - end - 1);
    } else if (sequence == "\x1b[5~") cursor = 0;
    else if (sequence == "\x1b[6~") cursor = text.size();
}

std::expected<vector<std::byte>, string> TuiDocumentEditor::apply() const {
    if (!active || !editing) return std::unexpected("Open a document before applying edits.");
    if (text == original) return source.packet.payload;
    if (whole_packet) return edit_packet_json(source.packet, source.context, text);
    return edit_packet_document(source.packet, source.context, path, text);
}

vector<string> TuiDocumentEditor::render(vector<string> screen, size_t columns) const {
    if (screen.size() < 10 || columns < 30) return screen;
    std::fill(screen.begin(), screen.end(), "");
    const auto width = columns - 1;
    const auto kind = whole_packet ? "Packet JSON" : format == PacketDocumentFormat::Nbt ? "NBT typed JSON" : format == PacketDocumentFormat::Json ? "JSON" : "JSON quoted string";
    screen[0] = "Document editor | draft " + to_string(source.id) + " | " + (editing ? path + " | " + kind : paths.empty() ? "no document" : "choose value");
    screen[1] = packet_name(source.packet, source.context) + " | " + (source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID " + to_string(source.packet.identifier) + " | protocol " + to_string(source.context.protocol_version) + " | " + to_string(source.packet.payload.size()) + " bytes";
    if (paths.empty() && !editing) {
        screen[2] = "Packet JSON requires a fully decoded layout. NBT and text values open as complete documents.";
        for (size_t row = 0; row < screen.size() - 8 && row < details.size(); ++row) screen[row + 4] = details[row];
    } else if (!editing) {
        const auto rows = screen.size() - 8;
        const auto first = selected >= rows ? selected - rows + 1 : 0;
        for (size_t row = 0; row < rows && first + row < paths.size(); ++row) screen[row + 3] = (first + row == selected ? "> " : "  ") + paths[first + row];
    } else {
        vector<string> lines;
        string displayed = text;
        displayed.insert(cursor, "|");
        std::istringstream input(displayed);
        string line;
        while (std::getline(input, line)) lines.push_back(line);
        const auto position = static_cast<size_t>(std::count(text.begin(), text.begin() + cursor, '\n'));
        const auto begin = cursor == 0 || text.rfind('\n', cursor - 1) == string::npos ? 0 : text.rfind('\n', cursor - 1) + 1;
        const auto column = cursor - begin;
        const auto rows = screen.size() - 8;
        const auto first = position >= rows ? position - rows + 1 : 0;
        const auto skip = column + 8 >= width ? column + 12 - width : 0;
        for (size_t row = 0; row < rows && first + row < lines.size(); ++row) {
            const auto& item = lines[first + row];
            screen[row + 3] = to_string(first + row + 1) + " " + (skip ? "..." : "") + item.substr(min(skip, item.size()));
        }
        screen[2] = to_string(text.size()) + " bytes | " + (text == original ? "unchanged" : "edited") + " | line " + to_string(position + 1) + ", column " + to_string(column + 1);
    }
    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = editing ? "Arrows/Home/End/Delete | Enter newline | Ctrl+U clear | Ctrl+R restore | paste supported" : paths.empty() ? "Esc returns to the draft | Shift+E edits fields with path=value | e edits hex" : "Arrows or j/k select a value | Enter opens the complete document";
    screen.back() = editing ? "Ctrl+S validates and applies to draft | Esc cancels | Nothing sent" : "Esc cancels | Nothing sent";
    for (auto& item : screen) item = terminal_text(item, width);
    return screen;
}

}
