// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiByteInspector.hpp"

#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::max;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_INSPECTOR_PAYLOAD_BYTES = 64 * 1024;
constexpr size_t MAXIMUM_INSPECTOR_INPUT_CHARACTERS = 256 * 1024;
constexpr size_t MAXIMUM_SELECTED_BYTES = 64;
constexpr int INSPECTOR_PAGE_BYTES = 256;
constexpr size_t WIDE_DRAFT_COLUMNS = 120;
constexpr size_t WIDE_PACKET_COLUMNS = 100;
constexpr size_t MINIMUM_HEX_ROWS = 2;
constexpr size_t COMPACT_INSPECTOR_ROWS = 28;
constexpr size_t WIDE_COMPARISON_COLUMNS = 80;

string hex_byte(unsigned int value) {
    constexpr char digits[] = "0123456789abcdef";
    return string{digits[(value >> 4) & 15], digits[value & 15]};
}

string bit_text(unsigned int value, unsigned int mask) {
    string text;
    bool inside = false;
    for (int bit = 7; bit >= 0; --bit) {
        const bool selected = (mask & (1U << bit)) != 0;
        if (selected != inside) {
            text += selected ? '[' : ']';
        }
        text += value & (1U << bit) ? '1' : '0';
        inside = selected;
    }
    if (inside) {
        text += ']';
    }
    return text;
}

bool same_draft(const PacketDraft& left, const PacketDraft& right) {
    if (left.id != right.id || left.source_sequence != right.source_sequence || left.packet.identifier != right.packet.identifier) {
        return false;
    }
    const auto& before = left.context;
    const auto& after = right.context;
    if (before.protocol_version != after.protocol_version || before.state != after.state || before.direction != after.direction) {
        return false;
    }
    return left.packet.payload == right.packet.payload && left.original_payload == right.original_payload;
}

bool same_fields(const PacketFieldMap& before, const PacketFieldMap& after) {
    if (before.fields.size() != after.fields.size()) {
        return false;
    }
    for (size_t index = 0; index < before.fields.size(); ++index) {
        if (before.fields[index].path != after.fields[index].path || before.fields[index].type != after.fields[index].type) {
            return false;
        }
    }
    return true;
}

}

bool TuiByteInspector::open(std::uint64_t number, const PacketHistoryEntry& packet, string title) {
    if (packet.packet.payload.size() > MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
        return false;
    }
    close();
    session = number;
    entry = packet;
    label = move(title);
    fields = make_packet_field_map(entry.packet, entry.context);
    selected_field = 0;
    offset = 0;
    length = 8;
    little_endian = false;
    field_mode = false;
    candidates = fields.fields.empty();
    visible = true;
    follow_bytes();
    return true;
}

bool TuiByteInspector::open_draft(std::uint64_t number, const PacketDraft& source, DraftWorkspaceAccess workspace) {
    if (source.original_payload.size() > MAXIMUM_INSPECTOR_PAYLOAD_BYTES ||
        !open(number, {source.source_sequence, source.context, source.packet, false}, "draft " + to_string(source.id))) {
        return false;
    }
    draft = source;
    access = move(workspace);
    return true;
}

void TuiByteInspector::close() {
    detail_offset = 0;
    visible = false;
    field_mode = false;
    comparing = false;
    cancel_input();
    access = {};
    draft.reset();
    entry = {};
    fields = {};
    message.clear();
}

bool TuiByteInspector::input_active() const {
    return editing;
}

void TuiByteInspector::cancel_input() {
    editing = false;
    input.clear();
    text_input.reset();
    initial_input.clear();
    cursor = 0;
}

size_t TuiByteInspector::payload_extent() const {
    return comparing && draft ? max(entry.packet.payload.size(), draft->original_payload.size()) : entry.packet.payload.size();
}

size_t TuiByteInspector::selection_size() const {
    return offset < entry.packet.payload.size() ? min(length, entry.packet.payload.size() - offset) : 0;
}

std::optional<PacketDraft> TuiByteInspector::current_draft() const {
    if (!draft || !access.snapshot) {
        return {};
    }
    const auto workspace = access.snapshot(session);
    const auto found = std::find_if(workspace.drafts.begin(), workspace.drafts.end(), [this](const auto& item) { return item.id == draft->id; });
    return found == workspace.drafts.end() ? std::optional<PacketDraft>{} : *found;
}

void TuiByteInspector::begin_edit() {
    if (!draft || !access.change || !access.snapshot) {
        message = "Read-only snapshot. Create a draft to edit its bytes.";
        return;
    }
    const auto current = current_draft();
    if (!current) {
        message = "Draft deleted or session closed. Return to packets.";
        return;
    }
    if (!same_draft(*draft, *current)) {
        message = "Draft changed. Close and reopen its byte view.";
        return;
    }
    if (offset > entry.packet.payload.size() || (offset == entry.packet.payload.size() && offset)) {
        message = "Removed bytes have no editable range. Select an edited byte.";
        return;
    }
    if (field_mode &&
        (fields.status != StructuredDecodeStatus::Complete || selected_field >= fields.fields.size() || !fields.fields[selected_field].encoding)) {
        message = "Field edit needs a complete scalar layout. Press f for raw bytes.";
        return;
    }
    input = encode_packet_hex(span<const byte>(entry.packet.payload).subspan(offset, selection_size()));
    initial_input = input;
    cursor = input.size();
    editing = true;
    text_input.reset();
    message.clear();
}

expected<vector<byte>, string> TuiByteInspector::edited_payload(vector<byte> replacement) const {
    const size_t removed = selection_size();
    if (entry.packet.payload.size() - removed + replacement.size() > MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
        return unexpected("Edited draft exceeds 64 KiB. Nothing saved.");
    }
    vector<byte> payload = entry.packet.payload;
    if (field_mode) {
        const auto& field = fields.fields[selected_field];
        if (field.encoding->bits) {
            if (replacement.size() != removed) {
                return unexpected("Packed fields keep their byte width. Nothing saved.");
            }
            for (size_t index = 0; index < removed; ++index) {
                const auto mask = packet_field_byte_mask(field, offset + index);
                const auto original = to_integer<unsigned int>(payload[offset + index]);
                const auto edited = to_integer<unsigned int>(replacement[index]);
                replacement[index] = static_cast<byte>((original & (255U ^ mask)) | (edited & mask));
            }
        }
    }
    payload.erase(payload.begin() + offset, payload.begin() + offset + removed);
    payload.insert(payload.begin() + offset, replacement.begin(), replacement.end());
    return payload;
}

void TuiByteInspector::apply_edit() {
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }
    const auto current = current_draft();
    if (!current) {
        message = "Draft deleted or session closed. Nothing saved.";
        return;
    }
    if (!same_draft(*draft, *current)) {
        message = "Draft changed. Cancel and reopen its byte view.";
        return;
    }
    auto replacement = parse_packet_hex(input);
    if (!replacement) {
        message = replacement.error();
        return;
    }
    const size_t replacement_bytes = replacement->size();
    auto edited = edited_payload(move(*replacement));
    if (!edited) {
        message = edited.error();
        return;
    }
    vector<byte> payload = move(*edited);
    string path;
    if (field_mode) {
        path = fields.fields[selected_field].path;
    }
    auto mapped = make_packet_field_map({entry.packet.identifier, payload}, entry.context);
    if (field_mode && (mapped.status != StructuredDecodeStatus::Complete || !same_fields(fields, mapped))) {
        message = "Edit changes the field layout. Use byte mode for raw edits.";
        return;
    }
    const auto changed = access.change(session, {DraftAction::Edit, draft->id, payload});
    if (!changed) {
        message = changed.error();
        return;
    }
    auto updated = current_draft();
    auto expected_draft = *draft;
    expected_draft.packet.payload = payload;
    if (!updated || !same_draft(expected_draft, *updated)) {
        return;
    }
    draft = move(updated);
    entry.packet.payload = move(payload);
    fields = move(mapped);
    length = max(size_t{1}, replacement_bytes);
    offset = entry.packet.payload.empty() ? 0 : min(offset, entry.packet.payload.size() - 1);
    if (field_mode) {
        const auto found = std::find_if(fields.fields.begin(), fields.fields.end(), [&path](const PacketFieldRange& field) { return field.path == path; });
        if (found != fields.fields.end()) {
            select_field(static_cast<size_t>(found - fields.fields.begin()));
        }
    } else {
        follow_bytes();
    }
    cancel_input();
    message = "Saved to draft " + to_string(draft->id) + ". Nothing sent.";
}

void TuiByteInspector::paste_character(unsigned char value) {
    if (editing) {
        text_input.insert(input, cursor, value, MAXIMUM_INSPECTOR_INPUT_CHARACTERS, TuiTextLines::Whitespace);
        if (text_input.failed()) {
            message = text_input.error();
        }
    }
}

void TuiByteInspector::follow_bytes() {
    const auto overlaps = packet_fields_overlapping(fields, offset, selection_size());
    if (!overlaps.empty() && std::find(overlaps.begin(), overlaps.end(), selected_field) == overlaps.end()) {
        selected_field = overlaps.front();
    }
}

void TuiByteInspector::navigate(int amount) {
    if (editing || !payload_extent()) {
        return;
    }
    field_mode = false;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) + amount, 0LL, static_cast<long long>(payload_extent() - 1)));
    follow_bytes();
}

void TuiByteInspector::select_field(size_t index) {
    if (index >= fields.fields.size()) {
        return;
    }
    selected_field = index;
    offset = fields.fields[index].offset;
    length = fields.fields[index].length;
    candidates = false;
}

void TuiByteInspector::move_field(int amount) {
    if (fields.fields.empty()) {
        return;
    }
    const auto index = static_cast<size_t>(std::clamp(static_cast<long long>(selected_field) + amount, 0LL, static_cast<long long>(fields.fields.size() - 1)));
    select_field(index);
}

void TuiByteInspector::edit_key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
        message = "Edit cancelled. Draft unchanged.";
    } else if (value == '\r' || value == '\n' || value == TERMINAL_KEY_SAVE) {
        apply_edit();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        text_input.reset();
        cursor = 0;
    } else if (value == TERMINAL_KEY_RELOAD) {
        input = initial_input;
        text_input.reset();
        cursor = input.size();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(input, cursor);
    } else {
        paste_character(value);
    }
}

void TuiByteInspector::key(unsigned char value) {
    detail_offset = 0;
    if (editing) {
        edit_key(value);
        return;
    }
    if (value == 'e') {
        begin_edit();
        return;
    }
    if (value == 'c') {
        if (draft) {
            comparing = !comparing;
        } else {
            message = "Original/edited comparison is available in drafts.";
        }
        offset = payload_extent() ? min(offset, payload_extent() - 1) : 0;
        return;
    }
    if (value == 'f' && !fields.fields.empty()) {
        field_mode = !field_mode;
        candidates = false;
        if (field_mode) {
            select_field(selected_field);
        }
    } else if (value == 'i') {
        candidates = !candidates;
    } else if (value == 'h') {
        navigate(-1);
    } else if (value == 'l') {
        navigate(1);
    } else if (value == 'k') {
        if (field_mode) {
            move_field(-1);
        } else {
            navigate(-static_cast<int>(row_bytes));
        }
    } else if (value == 'j') {
        if (field_mode) {
            move_field(1);
        } else {
            navigate(static_cast<int>(row_bytes));
        }
    } else if (value == '[') {
        if (field_mode) {
            move_field(-TERMINAL_PAGE_STEP);
        } else {
            navigate(-INSPECTOR_PAGE_BYTES);
        }
    } else if (value == ']') {
        if (field_mode) {
            move_field(TERMINAL_PAGE_STEP);
        } else {
            navigate(INSPECTOR_PAGE_BYTES);
        }
    } else if (value == '0') {
        if (field_mode) {
            select_field(0);
        } else {
            offset = 0;
            follow_bytes();
        }
    } else if (value == '$') {
        if (field_mode && !fields.fields.empty()) {
            select_field(fields.fields.size() - 1);
        } else {
            offset = payload_extent() ? payload_extent() - 1 : 0;
            follow_bytes();
        }
    } else if (value == '+' || value == '=' || value == '-') {
        field_mode = false;
        length = min(length, MAXIMUM_SELECTED_BYTES);
        if (value == '-') {
            if (length > 1) {
                --length;
            }
        } else {
            length = min(length + 1, MAXIMUM_SELECTED_BYTES);
        }
        follow_bytes();
    } else if (value == 'n' || value == 'p') {
        if (field_mode) {
            move_field(value == 'n' ? 1 : -1);
        } else {
            const auto overlaps = packet_fields_overlapping(fields, offset, selection_size());
            const auto found = std::find(overlaps.begin(), overlaps.end(), selected_field);
            if (!overlaps.empty()) {
                const auto index = found == overlaps.end() ? size_t{0} : static_cast<size_t>(found - overlaps.begin());
                selected_field = overlaps[(index + (value == 'n' ? 1 : overlaps.size() - 1)) % overlaps.size()];
            }
        }
    } else if (value == 't') {
        little_endian = !little_endian;
    }
}

vector<string> TuiByteInspector::field_details(const PacketFieldRange& field) const {
    vector<string> lines{
        "Field: " + field.path + " [" + field.type + ", @" + to_string(field.offset) + "+" + to_string(field.length) + "]", "Value: " + field.value};
    if (!field.encoding || !field.encoding->bits) {
        lines.push_back("Range: full bytes; offsets exclude packet ID, compression and framing.");
        if (!field.encoding) {
            lines.push_back("This range is structural or opaque; it has no scalar editor.");
        }
        return lines;
    }
    const auto& encoding = *field.encoding;
    lines.push_back("Packed: " + to_string(encoding.bits) + " bits, lsb=" + to_string(encoding.shift) + " in @" + to_string(encoding.offset) + "+" +
        to_string(encoding.length) + " (network byte order)");
    string masks = "Masks:";
    string bits = "Bits:";
    for (size_t index = field.offset; index < field.offset + field.length; ++index) {
        const auto mask = packet_field_byte_mask(field, index);
        masks += " @" + to_string(index) + "=" + hex_byte(mask);
        if (mask != 255) {
            bits += " @" + to_string(index) + "=" + bit_text(to_integer<unsigned int>(entry.packet.payload[index]), mask);
        }
    }
    lines.push_back(move(masks));
    if (bits != "Bits:") {
        lines.push_back(move(bits));
    }
    lines.push_back("Brackets in Bits mark this field's bits, including boundaries shared with other fields.");
    return lines;
}

void TuiByteInspector::escape(string_view sequence) {
    if (editing) {
        if (sequence == "\x1b[C" || sequence == "\x1bOC") {
            cursor = tui_next_character(input, cursor);
        } else if (sequence == "\x1b[D" || sequence == "\x1bOD") {
            cursor = tui_previous_character(input, cursor);
        } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
            cursor = 0;
        } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
            cursor = input.size();
        } else if (sequence == "\x1b[3~" && cursor < input.size()) {
            input.erase(cursor, tui_next_character(input, cursor) - cursor);
        }
        return;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        key('k');
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        key('j');
    } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
        key('l');
    } else if (sequence == "\x1b[D" || sequence == "\x1bOD") {
        key('h');
    } else if (sequence == "\x1b[5~") {
        key('[');
    } else if (sequence == "\x1b[6~") {
        key(']');
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        key('0');
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        key('$');
    }
}

void TuiByteInspector::render_header(TuiPage& page) const {
    const auto& bytes = entry.packet.payload;
    const size_t selected = selection_size();
    page.title = string(draft ? "Bytes | Local draft | " : "Bytes | Read-only snapshot | ") + label;
    std::ostringstream identity;
    identity << "0x" << std::hex << entry.packet.identifier;
    page.status.push_back(packet_name(entry.packet, entry.context) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") +
        " | " + identity.str() + " | protocol " + to_string(entry.context.protocol_version) + " | " + to_string(bytes.size()) + " payload bytes");
    page.status.push_back("Payload offset " + to_string(offset) + " | selected " + to_string(selected) + "/" + to_string(length) + " bytes | " +
        (little_endian ? "little-endian" : "big-endian") + " candidates");
    string status = "unknown";
    switch (fields.status) {
        case StructuredDecodeStatus::Complete:
            status = "complete";
            break;
        case StructuredDecodeStatus::Partial:
            status = "partial";
            break;
        case StructuredDecodeStatus::Malformed:
            status = "malformed";
            break;
        default:
            break;
    }
    string layout = "Layout: " + status + " (" + to_string(fields.consumed) + "/" + to_string(bytes.size()) + "B) | [xx] bytes, {xx} bits";
    if (draft) {
        size_t changes = 0;
        for (size_t index = 0; index < max(bytes.size(), draft->original_payload.size()); ++index) {
            if (index >= bytes.size() || index >= draft->original_payload.size() || bytes[index] != draft->original_payload[index]) {
                ++changes;
            }
        }
        page.status.front() += " | original " + to_string(draft->original_payload.size()) + 'B';
        layout += " | " + to_string(changes) + " changed";
    }
    page.status.push_back(layout);
}

vector<string> TuiByteInspector::detail_panel(const vector<size_t>& overlaps, size_t selected, size_t width, size_t screen_rows) const {
    const auto& bytes = entry.packet.payload;
    const bool show_candidates = candidates || (!field_mode && overlaps.empty());
    vector<string> panel;
    if (show_candidates) {
        if (overlaps.empty()) {
            panel.push_back("No mapped field at selection; remaining bytes stay opaque.");
        }
        for (const auto& line : interpret_packet_bytes(span<const byte>(bytes).subspan(min(offset, bytes.size()), selected), little_endian)) {
            for (size_t start = 0; start < line.size(); start += width) {
                panel.push_back(line.substr(start, width));
            }
        }
    } else {
        if (field_mode && selected_field < fields.fields.size()) {
            const auto& field = fields.fields[selected_field];
            panel.push_back("Fields: " + to_string(selected_field + 1) + '/' + to_string(fields.fields.size()) + " | arrows/jk select; hex follows the field");
            panel.push_back("> " + field.path + " = " + field.value + " [@" + to_string(field.offset) + '+' + to_string(field.length) + ']');
            const auto details = field_details(field);
            panel.insert(panel.end(), details.begin(), details.end());
            return panel;
        }
        const auto rows = min(size_t{5}, (screen_rows - 10) / 3);
        const auto& indices = overlaps;
        panel.push_back("Fields overlapping selection: " + to_string(overlaps.size()) + " | n/p choose overlap; f follows its bytes");
        const auto current = static_cast<size_t>(std::find(indices.begin(), indices.end(), selected_field) - indices.begin());
        const auto count = indices.size();
        const auto first = current >= rows ? current - rows + 1 : 0;
        for (size_t row = 0; row < rows && first + row < count; ++row) {
            const auto index = indices[first + row];
            const auto& field = fields.fields[index];
            panel.push_back(string(index == selected_field ? "> " : "  ") + field.path + " = " + field.value + " [@" + to_string(field.offset) + "+" +
                to_string(field.length) + "]");
        }
        if (first || first + rows < count) {
            panel.push_back("More fields available; use n/p to cycle all overlaps.");
        }
        if (selected_field < fields.fields.size()) {
            auto details = field_details(fields.fields[selected_field]);
            panel.insert(panel.end(), details.begin(), details.end());
        }
    }
    return panel;
}

unsigned int TuiByteInspector::selection_mask(size_t index, size_t selected_bytes) const {
    if (field_mode && selected_field < fields.fields.size()) {
        return packet_field_byte_mask(fields.fields[selected_field], index);
    }
    if (index >= offset && index - offset < selected_bytes) {
        return 255;
    }
    return 0;
}

string TuiByteInspector::hex_row(size_t start, size_t selected_bytes, vector<TuiTextRange>& highlights) const {
    const auto& bytes = entry.packet.payload;
    ostringstream line;
    line << std::hex << std::setfill('0') << std::setw(comparing ? 6 : 8) << start << (comparing ? " O " : "  ");
    if (comparing) {
        const auto& original = draft->original_payload;
        for (size_t index = start; index < start + row_bytes; ++index) {
            if (index >= payload_extent()) {
                line << "   ";
                continue;
            }
            const bool changed = index >= original.size() || index >= bytes.size() || original[index] != bytes[index];
            line << (changed ? '*' : ' ');
            if (index < original.size()) {
                if (selection_mask(index, selected_bytes)) {
                    highlights.push_back({static_cast<size_t>(line.tellp()), 2});
                }
                line << std::setw(2) << to_integer<unsigned int>(original[index]);
            } else {
                line << "--";
            }
        }
        line << " | E ";
    }
    string ascii;
    for (size_t index = start; index < start + row_bytes; ++index) {
        if (index >= bytes.size()) {
            if (comparing && index < payload_extent()) {
                line << "* -- ";
            } else {
                line << (draft ? "     " : "    ");
            }
            continue;
        }
        const auto value = to_integer<unsigned int>(bytes[index]);
        if (draft) {
            const bool changed = index >= draft->original_payload.size() || bytes[index] != draft->original_payload[index];
            line << (changed ? '*' : ' ');
        }
        const auto mask = selection_mask(index, selected_bytes);
        char opening = ' ';
        char closing = ' ';
        if (mask == 255) {
            opening = '[';
            closing = ']';
        } else if (mask != 0) {
            opening = '{';
            closing = '}';
        }
        line << opening;
        if (mask) {
            highlights.push_back({static_cast<size_t>(line.tellp()), 2});
        }
        line << std::setw(2) << value << closing;
        ascii += value >= ' ' && value <= '~' ? static_cast<char>(value) : '.';
    }
    if (!comparing) {
        line << " |";
        const auto first_ascii = static_cast<size_t>(line.tellp());
        for (size_t index = 0; index < ascii.size(); ++index) {
            if (selection_mask(start + index, selected_bytes)) {
                highlights.push_back({first_ascii + index, 1});
            }
        }
        line << ascii << '|';
    }
    return line.str();
}

void TuiByteInspector::render_footer(TuiPage& page, size_t width, size_t selected) const {
    page.message = message;
    page.shortcuts = {field_mode ? "j/k fields | h/l bytes | PgUp/Dn fields | n/p overlaps" : "Arrows/hjkl bytes | +/- length | n/p overlaps | 0/$ start/end"};
    page.actions = {{"f Fields/bytes", 'f'}, {"i Candidates", 'i'}, {"t Endian", 't'}, {"u Back", 'u'}};
    if (draft) {
        page.actions.insert(page.actions.begin(), {{"e Edit", 'e'}, {"c Compare", 'c'}});
    }
    if (comparing) {
        page.shortcuts = {"O original | E edited | * differs at same offset | -- missing | c back"};
    }
    if (!editing) {
        return;
    }
    if (message.empty()) {
        page.message = "Replace @" + to_string(offset) + '+' + to_string(selected);
        if (field_mode) {
            page.message += " | field " + fields.fields[selected_field].path;
            if (fields.fields[selected_field].encoding->bits) {
                page.message += " | other bits preserved";
            }
        } else {
            page.message += " | raw bytes; length may change";
        }
    }
    constexpr size_t HEX_PROMPT_COLUMNS = 6;
    const size_t available = width > HEX_PROMPT_COLUMNS ? width - HEX_PROMPT_COLUMNS : 1;
    const size_t start = cursor >= available ? cursor - available + 1 : 0;
    auto displayed = input.substr(start, available);
    displayed.insert(cursor - start, "|");
    page.prompt = "Hex: " + displayed;
    page.shortcuts = {"Enter/Ctrl+S saves locally | Esc cancels | Ctrl+U clear | Ctrl+R restore"};
    page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
}

void TuiByteInspector::scroll_to(size_t offset) {
    detail_offset = offset;
}

TuiPage TuiByteInspector::render(size_t rows, size_t columns) {
    TuiPage page;
    const size_t extent = payload_extent();
    offset = extent > 0 ? min(offset, extent - 1) : 0;
    const size_t selected_bytes = selection_size();
    const auto overlaps = packet_fields_overlapping(fields, offset, selected_bytes);
    render_header(page);
    render_footer(page, columns, selected_bytes);
    constexpr size_t HORIZONTAL_INSPECTOR_COLUMNS = 140;
    page.stacked = columns < HORIZONTAL_INSPECTOR_COLUMNS;
    const bool compact = page.stacked && rows < COMPACT_INSPECTOR_ROWS;
    const size_t hex_columns = page.stacked ? columns : columns / 2;
    const size_t wide_columns = draft ? WIDE_DRAFT_COLUMNS : WIDE_PACKET_COLUMNS;
    row_bytes = hex_columns >= wide_columns && !comparing ? 16 : 8;
    if (comparing && hex_columns < WIDE_COMPARISON_COLUMNS) {
        row_bytes = 4;
    }
    page.primary.title = comparing ? "Original and edited bytes" : "Hex and ASCII";
    page.primary.wrap = false;
    page.primary.highlight_selected_row = false;
    page.secondary.title = field_mode ? "Decoded field" : "Selection details";
    page.secondary.offset = detail_offset;
    page.primary_columns = columns / 2;
    const size_t detail_columns = page.stacked ? columns : columns - page.primary_columns;
    page.secondary.lines = detail_panel(overlaps, selected_bytes, detail_columns > 2 ? detail_columns - 2 : 1, std::max(rows, size_t{MINIMUM_TERMINAL_ROWS}));
    if (compact) {
        page.stacked = false;
    }
    const size_t content_rows = tui_panel_rows(page, rows);
    size_t hex_rows = content_rows;
    if (page.stacked || compact) {
        size_t detail_rows = 0;
        const size_t detail_width = detail_columns > 2 ? detail_columns - 2 : 1;
        for (const auto& line : page.secondary.lines) {
            detail_rows += std::max(size_t{1}, wrap_terminal_lines(line, detail_width).size());
        }
        const size_t payload_rows = (extent + row_bytes - 1) / row_bytes;
        const size_t minimum_rows = min(payload_rows, MINIMUM_HEX_ROWS);
        const size_t remaining = std::max(minimum_rows, content_rows > detail_rows ? content_rows - detail_rows : 1);
        page.primary_rows = std::max(size_t{1}, min({remaining, payload_rows, content_rows / 2}));
        hex_rows = page.primary_rows;
    }
    const size_t current_row = offset / row_bytes;
    size_t last_row = current_row;
    if (selected_bytes > 0) {
        last_row = min((offset + selected_bytes - 1) / row_bytes, current_row + hex_rows - 1);
    }
    const size_t first_row = last_row >= hex_rows ? last_row - hex_rows + 1 : 0;
    for (size_t row = 0; row < hex_rows; ++row) {
        const size_t start = (first_row + row) * row_bytes;
        if (start >= extent) {
            break;
        }
        auto& highlights = page.primary.highlights.emplace_back();
        page.primary.lines.push_back(hex_row(start, selected_bytes, highlights));
    }
    if (!page.primary.lines.empty()) {
        page.primary.selected = current_row - first_row;
    }
    if (compact) {
        page.primary.title += " | " + page.secondary.title;
        page.primary.lines.insert(page.primary.lines.end(), page.secondary.lines.begin(), page.secondary.lines.end());
        page.primary.offset = detail_offset;
        page.primary.wrap = true;
        page.secondary = {};
    }
    return page;
}

}
