// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiByteInspector.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketHex.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::max;
using std::min;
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

bool same_draft(const PacketDraft& left, const PacketDraft& right) {
    if (
        left.id != right.id ||
        left.source_sequence != right.source_sequence ||
        left.packet.identifier != right.packet.identifier
    ) {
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
    label = std::move(title);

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
        !open(number, {source.source_sequence, source.context, source.packet, false}, community_messages().text("tui.byteinspector.draft", {{"source_id", to_string(source.id)}}))) {
        return false;
    }

    draft = source;
    access = std::move(workspace);

    return true;
}

bool TuiByteInspector::open_held(std::uint64_t number, const InterceptionSnapshot& source, InterceptionWorkspaceAccess workspace) {
    if (!source.held || !open(number, *source.held, community_messages().text("tui.byteinspector.held", {{"held_sequence", to_string(source.held->sequence)}}))) {
        return false;
    }

    held = source;
    held_access = std::move(workspace);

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
        return current.ready &&
            current.held &&
            current.held->sequence == held->held->sequence &&
            current.edit_revision == held->edit_revision &&
            current.held->packet.identifier == held->held->packet.identifier &&
            current.held->packet.payload == held->held->packet.payload &&
            current.held->context.protocol_version == held->held->context.protocol_version &&
            current.held->context.state == held->held->context.state &&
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
    const auto found = std::find_if(workspace.drafts.begin(), workspace.drafts.end(), [this](const auto& item) {
        return item.id == draft->id;
    });

    return found == workspace.drafts.end() ? std::optional<PacketDraft>{} : *found;
}

void TuiByteInspector::begin_edit() {
    if (
        !writable() ||
        (draft && (!access.change || !access.snapshot)) ||
        (held && (!held_access.command || !held_access.snapshot))
    ) {
        message = community_messages().text("tui.byteinspector.read_only_snapshot_create_a_draft_to_edit_its");
        return;
    }

    if (!source_matches()) {
        if (held) {
            message = community_messages().text("tui.byteinspector.held_packet_changed_or_released_close_and_reopen_its");
        } else if (current_draft()) {
            message = community_messages().text("tui.byteinspector.draft_changed_close_and_reopen_its_byte_view");
        } else {
            message = community_messages().text("tui.byteinspector.draft_deleted_or_session_closed_return_to_packets");
        }

        return;
    }

    if (offset > entry.packet.payload.size() || (offset == entry.packet.payload.size() && offset)) {
        message = community_messages().text("tui.byteinspector.removed_bytes_have_no_editable_range_select_an_edited");
        return;
    }

    if (field_mode && (fields.status != StructuredDecodeStatus::Complete || selected_field >= fields.fields.size() || !fields.fields[selected_field].encoding)) {
        message = community_messages().text("tui.byteinspector.field_edit_needs_a_complete_scalar_layout_press_f");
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
        return unexpected(community_messages().text("tui.byteinspector.edited_draft_exceeds_64_kib_nothing_saved"));
    }

    vector<byte> payload = entry.packet.payload;

    if (field_mode) {
        const auto& field = fields.fields[selected_field];

        if (field.encoding->bits) {
            if (replacement.size() != removed) {
                return unexpected(community_messages().text("tui.byteinspector.packed_fields_keep_their_byte_width_nothing_saved"));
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
        if (held) {
            message = community_messages().text("tui.byteinspector.held_packet_changed_or_released_nothing_saved");
        } else if (current_draft()) {
            message = community_messages().text("tui.byteinspector.draft_changed_cancel_and_reopen_its_byte_view");
        } else {
            message = community_messages().text("tui.byteinspector.draft_deleted_or_session_closed_nothing_saved");
        }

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
        auto edited = edited_payload(std::move(*replacement));

        if (!edited) {
            message = edited.error();
            return;
        }

        payload = std::move(*edited);
    }

    string path;

    if (field_mode) {
        path = fields.fields[selected_field].path;
    }

    auto mapped = make_packet_field_map({entry.packet.identifier, payload}, entry.context);

    if (field_mode && (mapped.status != StructuredDecodeStatus::Complete || !same_fields(fields, mapped))) {
        message = community_messages().text("tui.byteinspector.edit_changes_the_field_layout_use_byte_mode_for");
        return;
    }

    if (held) {
        InterceptionCommand command{InterceptionAction::Edit};
        command.sequence = held->held->sequence;
        command.expected_revision = held->edit_revision;
        command.payload = payload;
        const auto result = held_access.command(session, command);
        const auto updated = held_access.snapshot(session);

        if (
            !updated.held ||
            updated.held->sequence != held->held->sequence ||
            updated.edit_revision == held->edit_revision ||
            !updated.edited ||
            updated.edited->payload != payload
        ) {
            message = result.empty() ? community_messages().text("tui.byteinspector.held_packet_changed_nothing_saved") : result;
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
            message = community_messages().text("tui.byteinspector.draft_changed_while_saving_close_and_reopen_its_byte");
            return;
        }

        draft = std::move(updated);
    }

    grid_editing = false;
    entry.packet.payload = std::move(payload);
    fields = std::move(mapped);
    length = max(size_t{1}, replacement_bytes);
    offset = entry.packet.payload.empty() ? 0 : min(offset, entry.packet.payload.size() - 1);

    if (field_mode) {
        const auto found = std::find_if(fields.fields.begin(), fields.fields.end(), [&path](const PacketFieldRange& field) {
            return field.path == path;
        });

        if (found != fields.fields.end()) {
            select_field(static_cast<size_t>(found - fields.fields.begin()));
        }
    } else {
        follow_bytes();
    }

    cancel_input();
    message = held ? community_messages().text("tui.byteinspector.saved_edits_to_held_packet") : community_messages().text("tui.byteinspector.saved_to_draft", {{"draft_id", to_string(draft->id)}});
}

void TuiByteInspector::paste_character(unsigned char value) {
    if (grid_editing) {
        if (input.size() < MAXIMUM_INSPECTOR_INPUT_CHARACTERS) {
            input.push_back(static_cast<char>(value));
        } else {
            paste_overflow = true;
            message = community_messages().text("tui.byteinspector.hex_paste_is_too_large_clear_it_with_ctrl");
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
        message = community_messages().text("tui.byteinspector.hex_paste_is_too_large_clear_it_with_ctrl");
        return;
    }

    const auto replacement = parse_packet_hex(input);

    if (!replacement) {
        message = community_messages().text("tui.byteinspector.paste_rejected_ctrl_u_clears_it", {{"replacement_error", replacement.error()}});
        return;
    }

    const auto count = replacement->size();

    if (insert_mode) {
        if (entry.packet.payload.size() + count > MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
            message = community_messages().text("tui.byteinspector.edited_payload_exceeds_64_kib_paste_rejected");
            return;
        }
    } else if (count > entry.packet.payload.size() - offset || (length > 1 && count != selection_size())) {
        message = community_messages().text("tui.byteinspector.overwrite_paste_must_fit_the_payload_and_match_the");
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
        message = community_messages().text("tui.byteinspector.edit_cancelled_packet_unchanged");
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
            message = community_messages().text("tui.byteinspector.enter_hex_digits_0_9_a_f_arrows_move");
            return;
        }

        if (insert_mode && !low_nibble) {
            if (entry.packet.payload.size() == MAXIMUM_INSPECTOR_PAYLOAD_BYTES) {
                message = community_messages().text("tui.byteinspector.edited_payload_exceeds_64_kib");
                return;
            }

            entry.packet.payload.insert(entry.packet.payload.begin() + offset, byte{0});
        }

        if (offset >= entry.packet.payload.size()) {
            message = community_messages().text("tui.byteinspector.end_of_payload_use_insert_to_add_bytes");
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
        message = community_messages().text("tui.workspace.edit_cancelled_draft_unchanged");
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
            message = community_messages().text("tui.byteinspector.original_edited_comparison_is_available_in_drafts");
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
        tui_edit_text(input, cursor, sequence);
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

    const bool over_grid = areas.primary.box.Contain(mouse.x, mouse.y) || (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse.x, mouse.y));

    if (
        over_grid &&
        mouse.motion == ftxui::Mouse::Pressed &&
        (mouse.button == ftxui::Mouse::WheelUp || mouse.button == ftxui::Mouse::WheelDown)
    ) {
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
                message = community_messages().text("tui.byteinspector.selection_limited_to_bytes", {{"maximum_selected_bytes", to_string(MAXIMUM_SELECTED_BYTES)}});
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

}
