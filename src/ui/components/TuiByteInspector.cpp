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
constexpr size_t MINIMUM_HEX_ROWS = 2;
constexpr size_t COMPACT_INSPECTOR_ROWS = 28;
constexpr TuiTone FIELD_TONES[]{TuiTone::Field, TuiTone::Type, TuiTone::Value};

size_t byte_grid_columns(size_t bytes, bool draft, bool comparing) {
    const size_t groups = (bytes - 1) / 4;
    if (comparing) {
        return 9 + bytes * 3 + groups + 5 + bytes * 5 + groups;
    }
    return 10 + bytes * (draft ? 5 : 4) + groups + 2 + bytes + 1;
}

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

bool TuiByteInspector::open_held(std::uint64_t number, const InterceptionSnapshot& source, InterceptionWorkspaceAccess workspace) {
    if (!source.held || !open(number, *source.held, "held #" + to_string(source.held->sequence))) {
        return false;
    }
    held = source;
    held_access = move(workspace);
    if (source.edited) {
        entry.packet = *source.edited;
        fields = make_packet_field_map(entry.packet, entry.context);
    }
    return true;
}

bool TuiByteInspector::writable() const {
    return draft.has_value() || held.has_value();
}

const vector<byte>& TuiByteInspector::original_payload() const {
    return held ? held->held->packet.payload : draft->original_payload;
}

bool TuiByteInspector::source_matches() const {
    if (held) {
        if (!held_access.snapshot) {
            return false;
        }
        const auto current = held_access.snapshot(session);
        return current.ready && current.held && current.held->sequence == held->held->sequence && current.edit_revision == held->edit_revision &&
            current.held->packet.identifier == held->held->packet.identifier && current.held->packet.payload == held->held->packet.payload &&
            current.held->context.protocol_version == held->held->context.protocol_version && current.held->context.state == held->held->context.state &&
            current.held->context.direction == held->held->context.direction;
    }
    const auto current = current_draft();
    return current && same_draft(*draft, *current);
}

void TuiByteInspector::refresh() {
    if (writable() && !source_matches()) {
        close();
    }
}

bool TuiByteInspector::focus_field(std::string_view path) {
    if (!visible || fields.status != StructuredDecodeStatus::Complete) {
        return false;
    }
    for (size_t index = 0; index < fields.fields.size(); ++index) {
        if (fields.fields[index].path == path) {
            select_field(index);
            field_mode = true;
            detail_offset = 0;
            return true;
        }
    }
    return false;
}

void TuiByteInspector::close() {
    detail_offset = 0;
    visible = false;
    field_mode = false;
    comparing = false;
    cancel_input();
    access = {};
    held_access = {};
    held.reset();
    first_hex_row = 0;
    scrollbar_drag.cancel();
    reveal_cursor = true;
    draft.reset();
    entry = {};
    fields = {};
    byte_cells.clear();
    field_rows.clear();
    message.clear();
}

bool TuiByteInspector::input_active() const {
    return editing;
}

void TuiByteInspector::cancel_input() {
    if (grid_editing) {
        entry.packet.payload = initial_payload;
        fields = make_packet_field_map(entry.packet, entry.context);
    }
    grid_editing = false;
    initial_payload.clear();
    editing = false;
    paste_overflow = false;
    input.clear();
    text_input.reset();
    initial_input.clear();
    cursor = 0;
}

size_t TuiByteInspector::payload_extent() const {
    return comparing && writable() ? max(entry.packet.payload.size(), original_payload().size()) : entry.packet.payload.size();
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
    if (!writable() || (draft && (!access.change || !access.snapshot)) || (held && (!held_access.command || !held_access.snapshot))) {
        message = "Read-only snapshot. Create a draft to edit its bytes.";
        return;
    }
    if (!source_matches()) {
        message = held ? "Held packet changed or released. Close and reopen its byte view." : current_draft() ? "Draft changed. Close and reopen its byte view." : "Draft deleted or session closed. Return to packets.";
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
    if (grid_editing) {
        finish_paste();
        if (!input.empty()) {
            return;
        }
    }
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }
    if (!source_matches()) {
        message = held ? "Held packet changed or released. Nothing saved." : current_draft() ? "Draft changed. Cancel and reopen its byte view." : "Draft deleted or session closed. Nothing saved.";
        return;
    }
    vector<byte> payload;
    size_t replacement_bytes = length;
    if (grid_editing) {
        payload = entry.packet.payload;
    } else {
        auto replacement = parse_packet_hex(input);
        if (!replacement) {
            message = replacement.error();
            return;
        }
        replacement_bytes = replacement->size();
        auto edited = edited_payload(move(*replacement));
        if (!edited) {
            message = edited.error();
            return;
        }
        payload = move(*edited);
    }
    string path;
    if (field_mode) {
        path = fields.fields[selected_field].path;
    }
    auto mapped = make_packet_field_map({entry.packet.identifier, payload}, entry.context);
    if (field_mode && (mapped.status != StructuredDecodeStatus::Complete || !same_fields(fields, mapped))) {
        message = "Edit changes the field layout. Use byte mode for raw edits.";
        return;
    }
    if (held) {
        InterceptionCommand command{InterceptionAction::Edit};
        command.sequence = held->held->sequence;
        command.expected_revision = held->edit_revision;
        command.payload = payload;
        const auto result = held_access.command(session, command);
        const auto updated = held_access.snapshot(session);
        if (!updated.held || updated.held->sequence != held->held->sequence || updated.edit_revision == held->edit_revision ||
            !updated.edited || updated.edited->payload != payload) {
            message = result.empty() ? "Held packet changed; nothing saved." : result;
            return;
        }
        held = updated;
    } else {
        const auto changed = access.change(session, {DraftAction::Edit, draft->id, payload});
        if (!changed) {
            message = changed.error();
            return;
        }
        auto updated = current_draft();
        auto expected_draft = *draft;
        expected_draft.packet.payload = payload;
        if (!updated || !same_draft(expected_draft, *updated)) {
            message = "Draft changed while saving. Close and reopen its byte view.";
            return;
        }
        draft = move(updated);
    }
    grid_editing = false;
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
    message = held ? "Saved edits to held packet." : "Saved to draft " + to_string(draft->id) + ".";
}

void TuiByteInspector::paste_character(unsigned char value) {
    if (grid_editing) {
        if (input.size() < MAXIMUM_INSPECTOR_INPUT_CHARACTERS) {
            input.push_back(static_cast<char>(value));
        } else {
            paste_overflow = true;
            message = "Hex paste is too large. Clear it with Ctrl+U.";
        }
        return;
    }
    if (editing) {
        text_input.insert(input, cursor, value, MAXIMUM_INSPECTOR_INPUT_CHARACTERS, TuiTextLines::Whitespace);
        if (text_input.failed()) {
            message = text_input.error();
        }
    }
}

void TuiByteInspector::update_grid() {
    fields = make_packet_field_map(entry.packet, entry.context);
    follow_bytes();
    message.clear();
}

void TuiByteInspector::move_cursor(int nibbles) {
    reveal_cursor = true;
    const auto position = static_cast<long long>(offset * 2 + (low_nibble ? 1 : 0));
    const auto end = static_cast<long long>(entry.packet.payload.size() * 2);
    const auto next = static_cast<size_t>(std::clamp(position + nibbles, 0LL, end));
    offset = next / 2;
    low_nibble = next % 2 != 0;
    length = 1;
    follow_bytes();
}

void TuiByteInspector::finish_paste() {
    if (!grid_editing || input.empty()) {
        return;
    }
    if (paste_overflow) {
        message = "Hex paste is too large. Clear it with Ctrl+U.";
        return;
    }
    const auto replacement = parse_packet_hex(input);
    if (!replacement) {
        message = replacement.error() + " Paste rejected; Ctrl+U clears it.";
        return;
    }
    const auto count = replacement->size();
    if (insert_mode) {
        if (entry.packet.payload.size() + count > MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
            message = "Edited payload exceeds 64 KiB. Paste rejected.";
            return;
        }
    } else if (count > entry.packet.payload.size() - offset || (length > 1 && count != selection_size())) {
        message = "Overwrite paste must fit the payload and match the selected range. Use Insert to add bytes.";
        return;
    }
    if (insert_mode) {
        entry.packet.payload.insert(entry.packet.payload.begin() + offset, replacement->begin(), replacement->end());
    } else {
        std::copy(replacement->begin(), replacement->end(), entry.packet.payload.begin() + offset);
    }
    offset += count;
    low_nibble = false;
    length = 1;
    input.clear();
    update_grid();
}

void TuiByteInspector::grid_key(unsigned char value) {
    reveal_cursor = true;
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
        message = "Edit cancelled. Packet unchanged.";
    } else if (value == TERMINAL_KEY_SAVE || value == '\r' || value == '\n') {
        apply_edit();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        paste_overflow = false;
        message.clear();
    } else if (value == TERMINAL_KEY_RELOAD) {
        entry.packet.payload = initial_payload;
        offset = min(offset, entry.packet.payload.size());
        low_nibble = false;
        input.clear();
        paste_overflow = false;
        text_input.reset();
        update_grid();
    } else if (value == 'I') {
        insert_mode = !insert_mode;
        low_nibble = false;
    } else if (value == 'x' || value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (offset < entry.packet.payload.size()) {
            const auto count = selection_size();
            entry.packet.payload.erase(entry.packet.payload.begin() + offset, entry.packet.payload.begin() + offset + count);
            length = 1;
            low_nibble = false;
            update_grid();
        }
    } else {
        const auto digit = string_view("0123456789abcdef").find(static_cast<char>(value >= 'A' && value <= 'F' ? value + ('a' - 'A') : value));
        if (digit == string_view::npos) {
            message = "Enter hex digits 0-9, A-F. Arrows move; Ctrl+S applies locally.";
            return;
        }
        if (insert_mode && !low_nibble) {
            if (entry.packet.payload.size() == MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
                message = "Edited payload exceeds 64 KiB.";
                return;
            }
            entry.packet.payload.insert(entry.packet.payload.begin() + offset, byte{0});
        }
        if (offset >= entry.packet.payload.size()) {
            message = "End of payload. Use Insert to add bytes.";
            return;
        }
        const auto before = to_integer<unsigned int>(entry.packet.payload[offset]);
        entry.packet.payload[offset] = static_cast<byte>(low_nibble ? (before & 0xf0U) | digit : (before & 0x0fU) | (digit << 4));
        move_cursor(1);
        update_grid();
    }
}

void TuiByteInspector::follow_bytes() {
    reveal_cursor = true;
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
    reveal_cursor = true;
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
    if (grid_editing) {
        grid_key(value);
        return;
    }
    if (editing) {
        edit_key(value);
        return;
    }
    if (value == 'e' || value == 'E') {
        if (value == 'e' && writable()) {
            field_mode = false;
        }
        begin_edit();
        if (editing && value == 'e') {
            grid_editing = true;
            initial_payload = entry.packet.payload;
            input.clear();
            length = 1;
            low_nibble = false;
            insert_mode = false;
            comparing = false;
        }
        return;
    }
    if (value == 'c') {
        if (writable()) {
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
        lines.push_back("Range: payload bytes");
        if (!field.encoding) {
            lines.push_back("Structural range | read-only");
        }
        return lines;
    }
    const auto& encoding = *field.encoding;
    lines.push_back("Packed: " + to_string(encoding.bits) + " bits, lsb=" + to_string(encoding.shift) + " in @" + to_string(encoding.offset) + "+" +
        to_string(encoding.length) + " (network byte order)");
    string masks = "Masks: owned bits per byte";
    const string bits_label = "Bits: [owned bits]";
    string bits = bits_label;
    for (size_t index = field.offset; index < field.offset + field.length; ++index) {
        const auto mask = packet_field_byte_mask(field, index);
        masks += " @" + to_string(index) + "=" + hex_byte(mask);
        if (mask != 255) {
            bits += " @" + to_string(index) + "=" + bit_text(to_integer<unsigned int>(entry.packet.payload[index]), mask);
        }
    }
    lines.push_back(move(masks));
    if (bits != bits_label) {
        lines.push_back(move(bits));
    }
    return lines;
}

void TuiByteInspector::escape(string_view sequence) {
    if (grid_editing) {
        reveal_cursor = true;
        if (sequence == "\x1b[C" || sequence == "\x1bOC") {
            move_cursor(1);
        } else if (sequence == "\x1b[D" || sequence == "\x1bOD") {
            move_cursor(-1);
        } else if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            move_cursor(-static_cast<int>(row_bytes * 2));
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            move_cursor(static_cast<int>(row_bytes * 2));
        } else if (sequence == "\x1b[5~" || sequence == "\x1b[6~") {
            move_cursor(sequence == "\x1b[5~" ? -INSPECTOR_PAGE_BYTES * 2 : INSPECTOR_PAGE_BYTES * 2);
        } else if (sequence == "\x1b[2~") {
            grid_key('I');
        } else if (sequence == "\x1b[3~") {
            grid_key('x');
        } else if (sequence == "\x1b[H" || sequence == "\x1bOH" || sequence == "\x1b[1~") {
            offset -= offset % row_bytes;
            low_nibble = false;
        } else if (sequence == "\x1b[F" || sequence == "\x1bOF" || sequence == "\x1b[4~") {
            offset = min(entry.packet.payload.size(), (offset / row_bytes + 1) * row_bytes - 1);
            low_nibble = false;
        }
        return;
    }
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
    page.title = string(held ? "Bytes | Held packet | " : draft ? "Bytes | Local draft | " : "Bytes | Read-only snapshot | ") + label;
    std::ostringstream identity;
    identity << "0x" << std::hex << entry.packet.identifier;
    page.status.push_back(packet_name(entry.packet, entry.context) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") +
        " | " + identity.str() + " | protocol " + to_string(entry.context.protocol_version) + " | " + to_string(bytes.size()) + " payload bytes");
    page.status.push_back("Payload offset " + to_string(offset) + " | selected " + to_string(selected) + "/" + to_string(length) + " bytes | " +
        (little_endian ? "little-endian" : "big-endian") + " candidates");
    string status = "unknown";
    TuiTone layout_tone = TuiTone::Muted;
    switch (fields.status) {
        case StructuredDecodeStatus::Complete:
            status = "complete";
            layout_tone = TuiTone::Value;
            break;
        case StructuredDecodeStatus::Partial:
            status = "partial";
            layout_tone = TuiTone::Modified;
            break;
        case StructuredDecodeStatus::Malformed:
            status = "malformed";
            layout_tone = TuiTone::Error;
            break;
        default:
            break;
    }
    string layout = "Layout: " + status + " (" + to_string(fields.consumed) + "/" + to_string(bytes.size()) + "B) | [xx] bytes, {xx} bits";
    if (writable()) {
        size_t changes = 0;
        for (size_t index = 0; index < max(bytes.size(), original_payload().size()); ++index) {
            if (index >= bytes.size() || index >= original_payload().size() || bytes[index] != original_payload()[index]) {
                ++changes;
            }
        }
        page.status.front() += " | original " + to_string(original_payload().size()) + 'B';
        layout += " | " + to_string(changes) + " changed";
    }
    page.status.push_back(layout);
    page.status_tones = {TuiTone::Muted, TuiTone::Accent, layout_tone};
}

TuiPanel TuiByteInspector::detail_panel(const vector<size_t>& overlaps, size_t selected, size_t screen_rows) {
    TuiPanel panel;
    panel.title = field_mode ? "Decoded fields" : "Selection details";
    panel.offset = detail_offset;
    panel.focused = field_mode;
    field_rows.clear();
    const auto& bytes = entry.packet.payload;
    const bool show_candidates = candidates || (!field_mode && overlaps.empty());
    if (show_candidates) {
        if (overlaps.empty()) {
            panel.lines.push_back("No decoded field covers these bytes.");
        }
        auto interpretations = interpret_packet_bytes(span<const byte>(bytes).subspan(min(offset, bytes.size()), selected), little_endian);
        panel.lines.insert(panel.lines.end(), interpretations.begin(), interpretations.end());
    } else {
        const size_t rows = screen_rows < COMPACT_INSPECTOR_ROWS && field_mode ? 1 : 5;
        const size_t count = field_mode ? fields.fields.size() : overlaps.size();
        const auto found = std::find(overlaps.begin(), overlaps.end(), selected_field);
        const size_t current = field_mode ? selected_field : static_cast<size_t>(found - overlaps.begin());
        const size_t first = current >= rows ? current - rows + 1 : 0;
        panel.lines.push_back(field_mode ? "Fields: " + to_string(selected_field + 1) + '/' + to_string(count)
                                        : "Fields overlapping selection: " + to_string(count));
        for (size_t row = first; row < count && row - first < rows; ++row) {
            const size_t index = field_mode ? row : overlaps[row];
            const auto& field = fields.fields[index];
            field_rows.emplace_back(panel.lines.size(), index);
            string line = string(index == selected_field ? "> " : "  ") + terminal_text(field.path, 1024) + " = " + terminal_text(field.value, 1024);
            line += " [@" + to_string(field.offset) + '+' + to_string(field.length) + ']';
            if (!field_mode && (field.offset < offset || field.offset + field.length > offset + selected)) {
                line += " [partial]";
            }
            panel.lines.push_back(move(line));
        }
        if (selected_field < fields.fields.size()) {
            const auto details = field_details(fields.fields[selected_field]);
            panel.lines.insert(panel.lines.end(), details.begin(), details.end());
        }
    }
    panel.styles.resize(panel.lines.size());
    for (size_t row = 0; row < panel.lines.size(); ++row) {
        auto& line = panel.lines[row];
        line = terminal_text(line, 4096);
        auto& styles = panel.styles[row];
        const auto value = line.find(" = ");
        const auto range = line.rfind(" [@");
        if (value != string::npos && range != string::npos && value < range) {
            styles.push_back({0, value, TuiTone::Field});
            styles.push_back({value + 3, range - value - 3, TuiTone::Value});
            styles.push_back({range, line.size() - range, line.ends_with("[partial]") ? TuiTone::Overlap : TuiTone::Muted});
        } else if (line.starts_with("Value: ")) {
            styles.push_back({7, line.size() - 7, TuiTone::Value});
        } else if (line.starts_with("Field: ")) {
            const auto type = line.find(" [");
            styles.push_back({7, type == string::npos ? line.size() - 7 : type - 7, TuiTone::Field});
            if (type != string::npos) {
                styles.push_back({type, line.size() - type, TuiTone::Type});
            }
        } else {
            styles.push_back({0, line.size(), TuiTone::Muted});
        }
    }
    for (const auto& [row, index] : field_rows) {
        panel.styles[row].front().tone = FIELD_TONES[index % 3];
        if (index == selected_field) {
            panel.highlights.resize(row + 1);
            panel.highlights[row].push_back({0, panel.lines[row].size()});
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

string TuiByteInspector::hex_row(size_t start, size_t selected_bytes, vector<TuiTextRange>& highlights,
    vector<TuiStyledRange>& styles, span<const TuiTone> tones, size_t row, size_t padding) {
    const auto& bytes = entry.packet.payload;
    ostringstream line;
    line << string(padding, ' ') << std::hex << std::setfill('0') << std::setw(comparing ? 6 : 8) << start << (comparing ? " O " : "  ");
    styles.push_back({0, padding + (comparing ? 9U : 10U), TuiTone::Muted});
    if (comparing) {
        const auto& original = original_payload();
        for (size_t index = start; index < start + row_bytes; ++index) {
            if (index > start && (index - start) % 4 == 0) {
                line << ' ';
            }
            if (index >= payload_extent()) {
                line << "   ";
                continue;
            }
            const bool changed = index >= original.size() || index >= bytes.size() || original[index] != bytes[index];
            line << (changed ? '*' : ' ');
            if (index < original.size()) {
                const auto column = static_cast<size_t>(line.tellp());
                byte_cells.push_back({row, column, 2, index});
                styles.push_back({column - 1, 3, changed ? TuiTone::Modified : TuiTone::Muted});
                if (selection_mask(index, selected_bytes)) {
                    highlights.push_back({column, 2});
                }
                line << std::setw(2) << to_integer<unsigned int>(original[index]);
            } else {
                styles.push_back({static_cast<size_t>(line.tellp()) - 1, 3, TuiTone::Modified});
                line << "--";
            }
        }
        line << " | E ";
    }
    string ascii;
    for (size_t index = start; index < start + row_bytes; ++index) {
        if (index > start && (index - start) % 4 == 0) {
            line << ' ';
        }
        if (index >= bytes.size()) {
            if (grid_editing && index == offset) {
                line << " [";
                byte_cells.push_back({row, static_cast<size_t>(line.tellp()), 2, index});
                line << "--]";
                continue;
            }
            if (comparing && index < payload_extent()) {
                styles.push_back({static_cast<size_t>(line.tellp()), 5, TuiTone::Modified});
                line << "* -- ";
            } else {
                line << (writable() ? "     " : "    ");
            }
            continue;
        }
        const auto value = to_integer<unsigned int>(bytes[index]);
        if (writable()) {
            const bool changed = index >= original_payload().size() || bytes[index] != original_payload()[index];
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
        const auto column = static_cast<size_t>(line.tellp());
        const bool changed = writable() && (index >= original_payload().size() || bytes[index] != original_payload()[index]);
        auto tone = tones[index - start];
        if (mask && mask != 255) {
            tone = TuiTone::Overlap;
        }
        if (changed) {
            tone = TuiTone::Modified;
        }
        styles.push_back({column - (writable() ? 2U : 1U), writable() ? 5U : 4U, tone});
        byte_cells.push_back({row, column, 2, index});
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
            const size_t position = start + index;
            const bool changed = writable() && (position >= original_payload().size() || bytes[position] != original_payload()[position]);
            const auto mask = selection_mask(position, selected_bytes);
            auto tone = tones[index];
            if (mask && mask != 255) {
                tone = TuiTone::Overlap;
            }
            if (changed) {
                tone = TuiTone::Modified;
            }
            styles.push_back({first_ascii + index, 1, tone});
            byte_cells.push_back({row, first_ascii + index, 1, position});
            if (selection_mask(start + index, selected_bytes)) {
                highlights.push_back({first_ascii + index, 1});
            }
        }
        line << ascii << string(row_bytes - ascii.size(), ' ') << '|';
    }
    return line.str();
}

void TuiByteInspector::render_footer(TuiPage& page, size_t width, size_t selected) const {
    page.message = message;
    page.message_tone = editing && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {field_mode ? "j/k fields | h/l bytes | PgUp/Dn fields | n/p overlaps" : "Arrows/hjkl bytes | +/- length | n/p overlaps | 0/$ start/end"};
    page.actions = {{field_mode ? "f Bytes" : "f Fields", 'f', !fields.fields.empty(), field_mode},
        {"i Candidates", 'i', true, candidates}, {little_endian ? "t Little-endian" : "t Big-endian", 't'}, {"u Back", 'u'}};
    if (writable()) {
        const bool scalar = fields.status == StructuredDecodeStatus::Complete && selected_field < fields.fields.size() &&
            fields.fields[selected_field].encoding.has_value();
        const bool editable = ((draft && access.change && access.snapshot) || (held && held_access.command && held_access.snapshot)) &&
            (offset == 0 || offset < entry.packet.payload.size());
        page.actions.insert(page.actions.begin(), {{"e Edit bytes", 'e', editable}, {"E Replace range", 'E', editable && (!field_mode || scalar)},
            {"c Compare", 'c', true, comparing}});
    }
    if (comparing) {
        page.shortcuts = {"O original | E edited | * differs at same offset | -- missing | c back"};
    }
    if (grid_editing) {
        page.message = message.empty() ? string(entry.packet.payload == initial_payload ? "No unsaved changes" : "UNSAVED local bytes") +
            " | " + (insert_mode ? "INSERT" : "OVERWRITE") + " | nibble " + (low_nibble ? "low" : "high") : message;
        page.shortcuts = {"Hex overwrites nibbles | Arrows move | Shift+click range | Insert toggles insertion | Delete removes bytes"};
        page.actions = {{"Ctrl+S Apply locally", TERMINAL_KEY_SAVE}, {"Esc Cancel", TERMINAL_KEY_ESCAPE},
            {insert_mode ? "I Overwrite" : "I Insert", 'I'}, {"x Delete bytes", 'x'}, {"Ctrl+R Undo all", TERMINAL_KEY_RELOAD}};
        return;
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

bool TuiByteInspector::scroll_bytes(int rows) {
    if (!visible || !separate_grid || (editing && !grid_editing)) {
        return false;
    }
    const auto extent = grid_editing ? max(payload_extent(), offset + 1) : payload_extent();
    const auto total = (extent + row_bytes - 1) / row_bytes;
    const auto maximum = total > visible_hex_rows ? total - visible_hex_rows : 0;
    first_hex_row = static_cast<size_t>(std::clamp(static_cast<long long>(first_hex_row) + rows, 0LL, static_cast<long long>(maximum)));
    reveal_cursor = false;
    return true;
}

bool TuiByteInspector::mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    if (!visible || !separate_grid || (editing && !grid_editing)) {
        return false;
    }
    if (scrollbar_drag.mouse(areas.primary, mouse, first_hex_row)) {
        reveal_cursor = false;
        return true;
    }
    const bool over_grid = areas.primary.box.Contain(mouse.x, mouse.y) ||
        (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse.x, mouse.y));
    if (over_grid && mouse.motion == ftxui::Mouse::Pressed &&
        (mouse.button == ftxui::Mouse::WheelUp || mouse.button == ftxui::Mouse::WheelDown)) {
        return scroll_bytes(mouse.button == ftxui::Mouse::WheelUp ? -1 : 1);
    }
    return false;
}

void TuiByteInspector::cancel_drag() {
    scrollbar_drag.cancel();
}

void TuiByteInspector::scroll_to(size_t offset) {
    detail_offset = offset;
}

bool TuiByteInspector::select_at(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    if (!visible || (editing && !grid_editing)) {
        return false;
    }
    const bool primary = areas.primary.box.Contain(x, y);
    const auto& panel = primary ? page.primary : page.secondary;
    const auto& area = primary ? areas.primary : areas.secondary;
    const auto visible_row = area.row_at(x, y);
    if (!visible_row) {
        return false;
    }
    size_t row = *visible_row;
    size_t column = static_cast<size_t>(x - area.box.x_min);
    if (panel.wrap) {
        size_t first = 0;
        const size_t width = static_cast<size_t>(std::max(1, area.box.x_max - area.box.x_min + 1));
        bool found = false;
        for (size_t index = 0; index < panel.lines.size(); ++index) {
            const auto safe = terminal_text(panel.lines[index], 4096);
            auto parts = wrap_terminal_lines(safe, width);
            if (parts.empty()) {
                parts.emplace_back();
            }
            if (row >= first && row - first < parts.size()) {
                const size_t part = row - first;
                column = tui_character_at_column(parts[part], column);
                for (size_t previous = 0; previous < part; ++previous) {
                    column += parts[previous].size();
                }
                row = index;
                found = true;
                break;
            }
            first += parts.size();
        }
        if (!found) {
            return false;
        }
    }
    if (primary) {
        for (const auto& cell : byte_cells) {
            if (cell.row != row || column < cell.column || column - cell.column >= cell.length) {
                continue;
            }
            reveal_cursor = true;
            low_nibble = grid_editing && cell.length == 2 && column != cell.column;
            const size_t anchor = offset;
            offset = extend ? min(anchor, cell.offset) : cell.offset;
            const size_t requested = extend ? max(anchor, cell.offset) - offset + 1 : 1;
            length = min(MAXIMUM_SELECTED_BYTES, requested);
            message.clear();
            if (requested > MAXIMUM_SELECTED_BYTES) {
                offset = cell.offset >= anchor ? cell.offset - length + 1 : cell.offset;
                message = "Selection limited to " + to_string(MAXIMUM_SELECTED_BYTES) + " bytes.";
            }
            field_mode = false;
            candidates = false;
            detail_offset = 0;
            follow_bytes();
            return true;
        }
    }
    if (primary && !page.secondary.title.empty()) {
        return false;
    }
    for (const auto& [field_row, index] : field_rows) {
        if (field_row == row) {
            field_mode = true;
            candidates = false;
            detail_offset = 0;
            select_field(index);
            return true;
        }
    }
    return false;
}

TuiPage TuiByteInspector::render(size_t rows, size_t columns, const TuiPaneSize& pane, bool toolbar) {
    TuiPage page;
    page.investigation = true;
    page.byte_inspector = true;
    page.resizable = !editing || grid_editing;
    byte_cells.clear();
    const size_t extent = grid_editing ? max(payload_extent(), offset + 1) : payload_extent();
    offset = grid_editing ? min(offset, entry.packet.payload.size()) : extent > 0 ? min(offset, extent - 1) : 0;
    const size_t selected_bytes = selection_size();
    const auto overlaps = packet_fields_overlapping(fields, offset, selected_bytes);
    render_header(page);
    render_footer(page, columns, selected_bytes);
    for (auto& action : page.actions) {
        if (action.key == 'i') {
            action.active = candidates || (!field_mode && overlaps.empty());
        }
    }
    constexpr size_t MINIMUM_DETAIL_COLUMNS = 40;
    const size_t previous_first_byte = first_hex_row * row_bytes;
    const size_t minimum_grid = byte_grid_columns(comparing ? 4 : 8, writable(), comparing) + 4;
    page.stacked = columns < minimum_grid + MINIMUM_DETAIL_COLUMNS;
    const bool compact = page.stacked && rows < COMPACT_INSPECTOR_ROWS && extent <= 8 && !pane.height_percent;
    separate_grid = !compact;
    const size_t preferred_bytes = extent <= 4 ? 4 : extent <= 8 ? 8 : comparing ? 8 : 16;
    const size_t desired_columns = byte_grid_columns(preferred_bytes, writable(), comparing) + 4;
    const size_t maximum_primary = columns > MINIMUM_DETAIL_COLUMNS ? columns - MINIMUM_DETAIL_COLUMNS : columns;
    page.primary_columns = min(maximum_primary, max(minimum_grid, desired_columns));
    if (!page.stacked && pane.width_percent) {
        const size_t minimum_columns = max(size_t{24}, byte_grid_columns(1, writable(), comparing) + 3);
        page.primary_columns = std::clamp(columns * *pane.width_percent / 100, minimum_columns, columns - 24);
    }
    const size_t hex_columns = page.stacked ? columns : page.primary_columns;
    row_bytes = 1;
    for (const size_t count : {size_t{2}, size_t{4}, size_t{8}, size_t{16}}) {
        if (byte_grid_columns(count, writable(), comparing) + 3 <= hex_columns) {
            row_bytes = count;
        }
    }
    if (extent <= 4) {
        row_bytes = min(row_bytes, size_t{4});
    } else if (extent <= 8) {
        row_bytes = min(row_bytes, size_t{8});
    }
    first_hex_row = previous_first_byte / row_bytes;
    const size_t grid_columns = byte_grid_columns(row_bytes, writable(), comparing);
    page.primary.title = comparing ? "Original and edited bytes" : "Hex and ASCII";
    page.primary.wrap = false;
    page.primary.highlight_selected_row = false;
    page.primary.focused = !field_mode;
    page.secondary = detail_panel(overlaps, selected_bytes, rows);
    if (compact) {
        page.stacked = false;
    }
    const size_t content_rows = tui_panel_rows(page, rows + (toolbar ? page.shortcuts.size() : 0));
    const size_t heading_rows = extent ? 1 : 0;
    size_t hex_rows = content_rows > heading_rows ? content_rows - heading_rows : 1;
    if (page.stacked || compact) {
        size_t detail_rows = 0;
        const size_t detail_columns = page.stacked || compact ? columns : columns - page.primary_columns;
        const size_t detail_width = detail_columns > 2 ? detail_columns - 2 : 1;
        for (const auto& line : page.secondary.lines) {
            detail_rows += std::max(size_t{1}, wrap_terminal_lines(line, detail_width).size());
        }
        const size_t payload_rows = (extent + row_bytes - 1) / row_bytes;
        const size_t minimum_rows = min(payload_rows, MINIMUM_HEX_ROWS);
        const size_t remaining = std::max(minimum_rows, content_rows > detail_rows ? content_rows - detail_rows : 1);
        hex_rows = std::max(size_t{1}, min({remaining, payload_rows, content_rows / 2}));
        page.primary_rows = hex_rows + heading_rows;
    }
    if (page.stacked && pane.height_percent) {
        page.primary_rows = std::clamp(content_rows * *pane.height_percent / 100, size_t{2}, max(size_t{2}, content_rows - 1));
        hex_rows = page.primary_rows - heading_rows;
    }
    const size_t current_row = offset / row_bytes;
    size_t last_row = current_row;
    if (selected_bytes > 0) {
        last_row = min((offset + selected_bytes - 1) / row_bytes, current_row + hex_rows - 1);
    }
    const size_t total_rows = (extent + row_bytes - 1) / row_bytes;
    const size_t edge_columns = !compact && total_rows > hex_rows ? 3 : 2;
    const size_t inner_columns = hex_columns > edge_columns ? hex_columns - edge_columns : 1;
    const size_t padding = inner_columns > grid_columns ? (inner_columns - grid_columns) / 2 : 0;
    if (extent > 0) {
        auto& heading = page.primary.heading;
        heading = string(padding + grid_columns, ' ');
        heading.replace(padding, 6, "OFFSET");
        if (comparing) {
            heading.replace(padding + 10, row_bytes < 4 ? 1 : 8, row_bytes < 4 ? "O" : "ORIGINAL");
            const size_t edited = padding + 9 + row_bytes * 3 + (row_bytes - 1) / 4 + 5;
            heading.replace(edited + 2, row_bytes < 4 ? 1 : 6, row_bytes < 4 ? "E" : "EDITED");
        } else {
            const size_t stride = writable() ? 5 : 4;
            for (size_t index = 0; index < row_bytes; ++index) {
                const size_t column = padding + 10 + index * stride + index / 4 + (writable() ? 2 : 1);
                heading.replace(column, 2, hex_byte(static_cast<unsigned int>(index)));
            }
            const size_t ascii = padding + 10 + row_bytes * stride + (row_bytes - 1) / 4 + 2;
            heading.replace(ascii, row_bytes < 4 ? 1 : 5, row_bytes < 4 ? "A" : "ASCII");
        }
    }
    first_hex_row = min(first_hex_row, total_rows > hex_rows ? total_rows - hex_rows : 0);
    visible_hex_rows = hex_rows;
    if (reveal_cursor && current_row < first_hex_row) {
        first_hex_row = current_row;
    } else if (reveal_cursor && last_row >= first_hex_row + hex_rows) {
        first_hex_row = last_row - hex_rows + 1;
    }
    const size_t first_row = first_hex_row;
    const size_t first_byte = first_row * row_bytes;
    vector<TuiTone> tones(hex_rows * row_bytes, TuiTone::Data);
    for (const auto index : packet_fields_overlapping(fields, first_byte, tones.size())) {
        const auto& field = fields.fields[index];
        const size_t end = min(field.offset + field.length, first_byte + tones.size());
        for (size_t position = max(field.offset, first_byte); position < end; ++position) {
            if (packet_field_byte_mask(field, position)) {
                auto& tone = tones[position - first_byte];
                tone = tone == TuiTone::Data ? FIELD_TONES[index % 3] : TuiTone::Overlap;
            }
        }
    }
    for (size_t row = 0; row < hex_rows; ++row) {
        const size_t start = (first_row + row) * row_bytes;
        if (start >= extent) {
            break;
        }
        auto& highlights = page.primary.highlights.emplace_back();
        auto& styles = page.primary.styles.emplace_back();
        page.primary.lines.push_back(hex_row(start, selected_bytes, highlights, styles, span<const TuiTone>(tones).subspan(row * row_bytes, row_bytes), compact ? row : first_row + row, padding));
    }
    if (!page.primary.lines.empty() && current_row >= first_row && current_row - first_row < hex_rows) {
        page.primary.selected = compact ? current_row - first_row : current_row;
    }
    if (!compact) {
        page.primary.viewport_owned = true;
        page.primary.reveal_selection = false;
        page.primary.total_rows = total_rows;
        page.primary.line_offset = first_row;
        page.primary.offset = first_row;
    }
    if (compact) {
        page.resizable = false;
        page.primary.title += " | " + page.secondary.title;
        page.primary.focused = true;
        for (auto& [row, field] : field_rows) {
            row += page.primary.lines.size();
        }
        page.primary.lines.insert(page.primary.lines.end(), page.secondary.lines.begin(), page.secondary.lines.end());
        page.primary.styles.insert(page.primary.styles.end(), page.secondary.styles.begin(), page.secondary.styles.end());
        page.primary.highlights.insert(page.primary.highlights.end(), page.secondary.highlights.begin(), page.secondary.highlights.end());
        page.primary.offset = grid_editing ? 0 : detail_offset;
        page.primary.wrap = true;
        page.secondary = {};
    }
    if (grid_editing) {
        for (const auto& cell : byte_cells) {
            if (cell.offset == offset && cell.length == 2) {
                page.primary.caret = TuiTextCursor{cell.row, cell.column + (low_nibble ? 1 : 0)};
                break;
            }
        }
    }
    return page;
}

}
