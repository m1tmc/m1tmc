#include "ui/TuiByteInspector.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::vector;

namespace {

string hex_byte(unsigned int value) {
    constexpr char digits[] = "0123456789abcdef";
    return string{digits[(value >> 4) & 15], digits[value & 15]};
}

string bit_text(unsigned int value, unsigned int mask) {
    string text;
    bool inside = false;
    for (int bit = 7; bit >= 0; --bit) {
        const bool selected = (mask & (1U << bit)) != 0;
        if (selected != inside) text += selected ? '[' : ']';
        text += value & (1U << bit) ? '1' : '0';
        inside = selected;
    }
    if (inside) text += ']';
    return text;
}

}

bool TuiByteInspector::open(std::uint64_t number, const PacketHistoryEntry& packet, string title) {
    if (packet.packet.payload.size() > 65536) return false;
    session = number;
    entry = packet;
    label = move(title);
    fields = make_packet_field_map(entry.packet, entry.context);
    selected_field = 0;
    offset = 0;
    length = 8;
    little_endian = field_mode = false;
    candidates = fields.fields.empty();
    visible = true;
    follow_bytes();
    return true;
}

void TuiByteInspector::close() {
    visible = field_mode = false;
    entry = {};
    fields = {};
}

void TuiByteInspector::follow_bytes() {
    const auto overlaps = packet_fields_overlapping(fields, offset, min(length, entry.packet.payload.size() - offset));
    if (!overlaps.empty() && std::find(overlaps.begin(), overlaps.end(), selected_field) == overlaps.end()) selected_field = overlaps.front();
}

void TuiByteInspector::navigate(int amount) {
    if (entry.packet.payload.empty()) return;
    field_mode = false;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) + amount, 0LL, static_cast<long long>(entry.packet.payload.size() - 1)));
    follow_bytes();
}

void TuiByteInspector::select_field(size_t index) {
    if (index >= fields.fields.size()) return;
    selected_field = index;
    offset = fields.fields[index].offset;
    length = fields.fields[index].length;
    candidates = false;
}

void TuiByteInspector::move_field(int amount) {
    if (fields.fields.empty()) return;
    const auto index = static_cast<size_t>(std::clamp(static_cast<long long>(selected_field) + amount, 0LL, static_cast<long long>(fields.fields.size() - 1)));
    select_field(index);
}

void TuiByteInspector::key(unsigned char value) {
    if (value == 'f' && !fields.fields.empty()) {
        field_mode = !field_mode;
        candidates = false;
        if (field_mode) select_field(selected_field);
    } else if (value == 'i') candidates = !candidates;
    else if (value == 'h') navigate(-1);
    else if (value == 'l') navigate(1);
    else if (value == 'k') { if (field_mode) move_field(-1); else navigate(-static_cast<int>(row_bytes)); }
    else if (value == 'j') { if (field_mode) move_field(1); else navigate(static_cast<int>(row_bytes)); }
    else if (value == '[') { if (field_mode) move_field(-10); else navigate(-256); }
    else if (value == ']') { if (field_mode) move_field(10); else navigate(256); }
    else if (value == '0') { if (field_mode) select_field(0); else { offset = 0; follow_bytes(); } }
    else if (value == '$') { if (field_mode && !fields.fields.empty()) select_field(fields.fields.size() - 1); else { offset = entry.packet.payload.empty() ? 0 : entry.packet.payload.size() - 1; follow_bytes(); } }
    else if (value == '+' || value == '=' || value == '-') {
        field_mode = false;
        length = min(length, size_t{64});
        if (value == '-') { if (length > 1) --length; }
        else length = min(length + 1, size_t{64});
        follow_bytes();
    } else if (value == 'n' || value == 'p') {
        if (field_mode) move_field(value == 'n' ? 1 : -1);
        else {
            const auto overlaps = packet_fields_overlapping(fields, offset, min(length, entry.packet.payload.size() - offset));
            const auto found = std::find(overlaps.begin(), overlaps.end(), selected_field);
            if (!overlaps.empty()) {
                const auto index = found == overlaps.end() ? size_t{0} : static_cast<size_t>(found - overlaps.begin());
                selected_field = overlaps[(index + (value == 'n' ? 1 : overlaps.size() - 1)) % overlaps.size()];
            }
        }
    } else if (value == 't') little_endian = !little_endian;
}

vector<string> TuiByteInspector::field_details(const PacketFieldRange& field) const {
    vector<string> lines{"Field: " + field.path + " [" + field.type + ", @" + to_string(field.offset) + "+" + to_string(field.length) + "]", "Value: " + field.value};
    if (!field.encoding || !field.encoding->bits) {
        lines.push_back("Range: full bytes; offsets exclude packet ID, compression and framing.");
        if (!field.encoding) lines.push_back("This range is structural or opaque; it has no scalar editor.");
        return lines;
    }
    const auto& encoding = *field.encoding;
    lines.push_back("Packed: " + to_string(encoding.bits) + " bits, lsb=" + to_string(encoding.shift) + " in @" + to_string(encoding.offset) + "+" + to_string(encoding.length) + " (network byte order)");
    string masks = "Masks:";
    string bits = "Bits:";
    for (size_t index = field.offset; index < field.offset + field.length; ++index) {
        const auto mask = packet_field_byte_mask(field, index);
        masks += " @" + to_string(index) + "=" + hex_byte(mask);
        if (mask != 255) bits += " @" + to_string(index) + "=" + bit_text(to_integer<unsigned int>(entry.packet.payload[index]), mask);
    }
    lines.push_back(move(masks));
    if (bits != "Bits:") lines.push_back(move(bits));
    lines.push_back("Brackets in Bits mark this field's bits, including boundaries shared with other fields.");
    return lines;
}

void TuiByteInspector::escape(string_view sequence) {
    if (sequence == "\x1b[A" || sequence == "\x1bOA") key('k');
    else if (sequence == "\x1b[B" || sequence == "\x1bOB") key('j');
    else if (sequence == "\x1b[C" || sequence == "\x1bOC") key('l');
    else if (sequence == "\x1b[D" || sequence == "\x1bOD") key('h');
    else if (sequence == "\x1b[5~") key('[');
    else if (sequence == "\x1b[6~") key(']');
    else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") key('0');
    else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") key('$');
}

vector<string> TuiByteInspector::render(vector<string> screen, size_t columns) {
    if (screen.size() < 24 || columns < 80) return screen;
    for (auto& line : screen) line.clear();
    const auto& bytes = entry.packet.payload;
    offset = bytes.empty() ? 0 : min(offset, bytes.size() - 1);
    const size_t selected = min(length, bytes.size() - offset);
    const auto overlaps = packet_fields_overlapping(fields, offset, selected);
    const auto width = min(columns - 1, size_t{199});
    screen[0] = "m1tmc | BYTE INSPECTOR | " + string(field_mode ? "FIELDS" : "BYTES") + " | session " + to_string(session) + " | " + label;
    screen[1] = "Name: " + packet_name(entry.packet, entry.context) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID " + to_string(entry.packet.identifier) + " | protocol " + to_string(entry.context.protocol_version) + " | " + to_string(bytes.size()) + " payload bytes";
    screen[2] = "Payload offset " + to_string(offset) + " | selected " + to_string(selected) + "/" + to_string(length) + " bytes | " + (little_endian ? "little-endian" : "big-endian") + " candidates";
    const auto status = fields.status == StructuredDecodeStatus::Complete ? "complete" : fields.status == StructuredDecodeStatus::Partial ? "partial" : fields.status == StructuredDecodeStatus::Malformed ? "malformed" : "unknown";
    screen[3] = "Layout: " + string(status) + " (" + to_string(fields.consumed) + "/" + to_string(bytes.size()) + "B) | [xx] full byte, {xx} selected field bits";
    row_bytes = columns >= 100 ? 16 : 8;
    const bool show_candidates = candidates || (!field_mode && overlaps.empty());
    vector<string> panel;
    if (show_candidates) {
        if (overlaps.empty()) panel.push_back("No mapped field at selection; remaining bytes stay opaque.");
        for (const auto& line : interpret_packet_bytes(span<const byte>(bytes).subspan(offset, selected), little_endian)) {
            for (size_t start = 0; start < line.size(); start += width) panel.push_back(line.substr(start, width));
        }
    } else {
        const auto rows = min(size_t{5}, (screen.size() - 10) / 3);
        const auto& indices = overlaps;
        panel.push_back(field_mode ? "Fields: " + to_string(selected_field + 1) + "/" + to_string(fields.fields.size()) + " | arrows/jk select; hex follows the field" : "Fields overlapping selection: " + to_string(overlaps.size()) + " | n/p choose overlap; f follows its bytes");
        const auto current = field_mode ? selected_field : static_cast<size_t>(std::find(indices.begin(), indices.end(), selected_field) - indices.begin());
        const auto count = field_mode ? fields.fields.size() : indices.size();
        const auto first = current >= rows ? current - rows + 1 : 0;
        for (size_t row = 0; row < rows && first + row < count; ++row) {
            const auto index = field_mode ? first + row : indices[first + row];
            const auto& field = fields.fields[index];
            panel.push_back(string(index == selected_field ? "> " : "  ") + field.path + " = " + field.value + " [@" + to_string(field.offset) + "+" + to_string(field.length) + "]");
        }
        if (first || first + rows < count) panel.push_back("More fields available; use " + string(field_mode ? "j/k or PgUp/PgDn." : "n/p to cycle all overlaps."));
        if (selected_field < fields.fields.size()) {
            auto details = field_details(fields.fields[selected_field]);
            panel.insert(panel.end(), details.begin(), details.end());
        }
    }
    const size_t maximum_panel = screen.size() - 9;
    if (panel.size() > maximum_panel) panel.resize(maximum_panel);
    const size_t hex_rows = screen.size() - panel.size() - 6;
    const size_t current_row = offset / row_bytes;
    const size_t first_row = current_row >= hex_rows ? current_row - hex_rows + 1 : 0;
    for (size_t row = 0; row < hex_rows; ++row) {
        const size_t start = (first_row + row) * row_bytes;
        if (start >= bytes.size()) break;
        ostringstream line;
        line << std::hex << std::setfill('0') << std::setw(8) << start << "  ";
        string ascii;
        for (size_t index = start; index < start + row_bytes; ++index) {
            if (index >= bytes.size()) { line << "    "; continue; }
            const auto value = to_integer<unsigned int>(bytes[index]);
            const auto mask = field_mode && selected_field < fields.fields.size() ? packet_field_byte_mask(fields.fields[selected_field], index) : index >= offset && index - offset < selected ? 255 : 0;
            line << (mask == 255 ? '[' : mask ? '{' : ' ') << std::setw(2) << value << (mask == 255 ? ']' : mask ? '}' : ' ');
            ascii += value >= 32 && value <= 126 ? static_cast<char>(value) : '.';
        }
        line << " |" << ascii << '|';
        screen[4 + row] = line.str();
    }
    for (size_t index = 0; index < panel.size(); ++index) screen[4 + hex_rows + index] = panel[index];
    screen[screen.size() - 2] = field_mode ? "j/k fields | h/l bytes | PgUp/Dn fields | f bytes | i candidates" : "Arrows/hjkl bytes | +/- length | f fields | n/p overlaps | i candidates";
    screen.back() = "0/$ start/end | t candidate endian | u back | Esc packets | Read-only snapshot";
    for (auto& line : screen) line = terminal_text(line, width);
    return screen;
}

}
