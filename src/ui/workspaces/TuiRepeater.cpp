// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiRepeater.hpp"

#include "ui/localization/Localization.hpp"

#include "codec/Hex.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "ui/components/TuiFieldInput.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::byte;
using std::clamp;
using std::expected;
using std::move;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HEX_INPUT_CHARACTERS = 128 * 1024;
constexpr size_t MAXIMUM_FIELD_EDIT_CHARACTERS = 8192;
constexpr long long MAXIMUM_REPEATER_DETAIL_LINES = 4096;

}

TuiRepeater::TuiRepeater(DraftWorkspaceAccess access) : access(move(access)) {
}

void TuiRepeater::refresh(optional<uint64_t> current_session, bool ready) {
    send_ready = ready;

    if (!send_ready && input_mode == InputMode::SendConfirmation) {
        cancel_input();
        message = community_messages().text("tui.repeater.connection_is_no_longer_ready_pending_send_cancelled");
    }

    if (session != current_session) {
        cancel_input();
        workspace = {};
        selected.reset();

        detail_offset = 0;
        comparing = false;
        message.clear();

        if (session) {
            message = community_messages().text("tui.repeater.connection_changed_pending_edit_send_cancelled");
        }

        session = current_session;
    }

    reload();
}

void TuiRepeater::create(const PacketHistoryEntry& entry) {
    if (!session || !access.create) {
        message = community_messages().text("tui.mutations.no_active_draft_workspace");
        return;
    }

    const auto created = access.create(*session, entry);

    if (!created) {
        message = created.error();
        return;
    }

    selected = *created;
    selected_field = 0;
    visible = true;
    comparing = false;

    cancel_input();
    detail_offset = 0;
    message = community_messages().text("tui.repeater.created_draft", {{"created", to_string(*created)}});

    reload();
}

void TuiRepeater::close() {
    cancel_input();
    access = {};
    workspace = {};
}

bool TuiRepeater::input_active() const {
    return input_mode != InputMode::None || document.active;
}

void TuiRepeater::cancel_input() {
    document.cancel();
    input_mode = InputMode::None;
    fields = {};
    input_source.reset();
    input.clear();
    text_input.reset();
}

void TuiRepeater::key(unsigned char value) {
    if (document.active) {
        if (value == TERMINAL_KEY_SAVE && document.editing) {
            apply_document();
        } else {
            document.key(value);
        }

        return;
    }

    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
        return;
    }

    switch (input_mode) {
        case InputMode::SendConfirmation:
            if (value == '\r' || value == '\n') {
                reload();

                if (input_mode != InputMode::SendConfirmation) {
                    return;
                }

                input_mode = InputMode::None;
                send_selected();
            }

            return;
        case InputMode::FieldSelection:
            if (value == 'j' || value == 'k') {
                move_selection(value == 'j' ? 1 : -1);
            } else if (value == '\r' || value == '\n') {
                const auto& field = fields.fields[selected_field];

                if (!field.encoding || packet_field_value_type(*field.encoding).empty()) {
                    message = community_messages().text("tui.repeater.this_structural_or_opaque_field_has_no_supported_encoder");
                    return;
                }

                const auto value = tui_field_input(input_source->packet, input_source->context, field);

                if (!value) {
                    message = value.error();
                    return;
                }

                input = *value;
                text_input.reset();
                input_mode = InputMode::FieldEdit;
                message.clear();
            }

            return;
        case InputMode::HexEdit:
        case InputMode::FieldEdit:
            edit_key(value);
            return;
        case InputMode::None:
            break;
    }

    const PacketDraft* draft = selected_draft();

    if (!draft) {
        message = community_messages().text("tui.repeater.no_draft_selected_f1_opens_packets_n_creates_a");
        return;
    }

    switch (value) {
        case 'J':
            document.open(*draft);
            break;
        case '\r':
        case '\n':
        case 'E':
            fields = make_packet_field_map(draft->packet, draft->context);

            if (fields.status != StructuredDecodeStatus::Complete || fields.fields.empty()) {
                message = fields.status == StructuredDecodeStatus::Malformed
                    ? community_messages().text("tui.repeater.payload_is_incomplete_or_invalid_create_a_valid_catalog")
                    : community_messages().text("tui.repeater.no_complete_structured_layout_is_available_supported_raw_edits");
                break;
            }

            input_source = *draft;
            selected_field = std::min(selected_field, fields.fields.size() - 1);
            input_mode = InputMode::FieldSelection;
            message.clear();
            break;
        case 'e':
            message.clear();
            input_source = *draft;
            input = draft->packet.payload.empty() ? "-" : encode_packet_hex(draft->packet.payload);
            text_input.reset();
            input_mode = InputMode::HexEdit;
            break;
        case 's': {
            if (!send_ready || !access.send) {
                message = community_messages().text("tui.repeater.sending_is_unavailable_for_this_connection_you_can_still");
                break;
            }

            const auto encoded = encode_injected_packet(draft->packet, draft->context, nullopt);

            if (!encoded) {
                message = encoded.error();
                break;
            }

            message.clear();
            input_source = *draft;
            input_mode = InputMode::SendConfirmation;
            break;
        }

        case 'c':
            comparing = !comparing;
            detail_offset = 0;
            break;
        case 'r':
            change_selected(DraftAction::Reset);
            break;
        case 'x':
            change_selected(DraftAction::Delete);
            break;
        default:
            break;
    }
}

void TuiRepeater::paste_character(unsigned char value) {
    if (document.active) {
        document.paste(value);
        return;
    }

    if (input_mode != InputMode::HexEdit && input_mode != InputMode::FieldEdit) {
        return;
    }

    const size_t limit = input_mode == InputMode::FieldEdit ? MAXIMUM_FIELD_EDIT_CHARACTERS : MAXIMUM_HEX_INPUT_CHARACTERS;
    text_input.append(input, value, limit, TuiTextLines::Whitespace);

    if (text_input.failed()) {
        message = text_input.error();
    }
}

void TuiRepeater::escape(string_view sequence) {
    if (input_mode == InputMode::FieldSelection) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            move_selection(-1);
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            move_selection(1);
        }

        return;
    }

    document.escape(sequence);
}

void TuiRepeater::move_selection(int offset) {
    if (input_mode == InputMode::FieldSelection) {
        const auto last_field = fields.fields.empty() ? 0LL : static_cast<long long>(fields.fields.size() - 1);
        selected_field = static_cast<size_t>(clamp(static_cast<long long>(selected_field) + offset, 0LL, last_field));
        return;
    }

    if (workspace.drafts.empty() || input_active()) {
        return;
    }

    const PacketDraft* draft = selected_draft();
    size_t index = 0;

    if (draft) {
        index = static_cast<size_t>(draft - workspace.drafts.data());
    }

    const long long next = clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(workspace.drafts.size() - 1));
    selected = workspace.drafts[static_cast<size_t>(next)].id;
    selected_field = 0;
    detail_offset = 0;
}

void TuiRepeater::scroll(int offset) {
    detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + offset, 0LL, MAXIMUM_REPEATER_DETAIL_LINES));
}

void TuiRepeater::scroll_to(size_t offset) {
    detail_offset = offset;
}

bool TuiRepeater::select_field_row(size_t row) {
    if (document.active) {
        return document.select_row(row);
    }

    if (input_mode != InputMode::FieldSelection || row >= fields.fields.size()) {
        return false;
    }

    selected_field = row;

    return true;
}

bool TuiRepeater::place_document_cursor(size_t line, size_t column) {
    return document.place_cursor(line, column);
}

optional<PacketHistoryEntry> TuiRepeater::inspection_packet() const {
    const PacketDraft* draft = selected_draft();

    if (!draft) {
        return nullopt;
    }

    return PacketHistoryEntry{draft->source_sequence, draft->context, draft->packet, false};
}

optional<PacketDraft> TuiRepeater::inspection_draft() const {
    const PacketDraft* draft = selected_draft();

    if (!draft) {
        return nullopt;
    }

    return *draft;
}

optional<string> TuiRepeater::inspection_field() const {
    if (input_mode == InputMode::FieldSelection && selected_field < fields.fields.size()) {
        return fields.fields[selected_field].path;
    }

    return {};
}

bool TuiRepeater::comparison_visible() const {
    return comparing;
}

void TuiRepeater::reload() {
    size_t previous_index = 0;

    if (const auto* draft = selected_draft()) {
        previous_index = static_cast<size_t>(draft - workspace.drafts.data());
    }

    if (session && access.snapshot) {
        workspace = access.snapshot(*session);
    } else {
        workspace = {};
    }

    if (selected_draft()) {
        if (input_mode == InputMode::SendConfirmation && !reviewed_draft_matches()) {
            cancel_input();
            message = community_messages().text("tui.repeater.draft_changed_pending_send_cancelled_review_the_current_payload");
        }

        return;
    }

    selected.reset();

    if (!workspace.drafts.empty()) {
        selected = workspace.drafts[std::min(previous_index, workspace.drafts.size() - 1)].id;
    }

    cancel_input();
    detail_offset = 0;
}

const PacketDraft* TuiRepeater::selected_draft() const {
    if (!selected) {
        return nullptr;
    }

    for (const PacketDraft& draft : workspace.drafts) {
        if (draft.id == *selected) {
            return &draft;
        }
    }

    return nullptr;
}

bool TuiRepeater::reviewed_draft_matches() const {
    const auto* draft = selected_draft();

    return
        draft &&
        input_source &&
        draft->id == input_source->id &&
        draft->source_sequence == input_source->source_sequence &&
        draft->packet.identifier == input_source->packet.identifier &&
        draft->packet.payload == input_source->packet.payload &&
        draft->original_payload == input_source->original_payload &&
        draft->context.protocol_version == input_source->context.protocol_version &&
        draft->context.state == input_source->context.state &&
        draft->context.direction == input_source->context.direction;
}

bool TuiRepeater::change_selected(DraftAction action, vector<byte> payload, string expression) {
    if (!session || !selected || !access.change) {
        message = community_messages().text("tui.repeater.select_a_draft_in_an_active_connection");
        return false;
    }

    const DraftCommand command{action, *selected, move(payload), move(expression)};
    const auto changed = access.change(*session, command);

    if (!changed) {
        message = changed.error();
        reload();
        return false;
    }

    switch (action) {
        case DraftAction::Edit:
            message = community_messages().text("tui.repeater.draft_updated");
            break;
        case DraftAction::EditField:
            message = community_messages().text("tui.repeater.field_updated");
            break;
        case DraftAction::Reset:
            message = community_messages().text("tui.repeater.draft_restored_to_its_original_payload");
            break;
        case DraftAction::Delete:
            message = community_messages().text("tui.repeater.draft_deleted");
            break;
    }

    reload();

    return true;
}

void TuiRepeater::edit_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (!text_input.ready()) {
            message = text_input.error();
            return;
        }

        reload();

        if (!reviewed_draft_matches()) {
            message = community_messages().text("tui.repeater.draft_changed_while_editing_cancel_and_reopen_its_current");
            return;
        }

        if (input_mode == InputMode::FieldEdit) {
            if (selected_field >= fields.fields.size()) {
                message = community_messages().text("tui.repeater.draft_changed_while_choosing_a_field_cancel_and_reopen");
                return;
            }

            const auto& field = fields.fields[selected_field];

            if (!change_selected(DraftAction::EditField, {}, tui_field_expression(field, input))) {
                return;
            }
        } else {
            const auto payload = parse_draft_hex(input);

            if (!payload) {
                message = payload.error();
                return;
            }

            if (!change_selected(DraftAction::Edit, *payload)) {
                return;
            }
        }

        cancel_input();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        text_input.reset();
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(input);
    } else {
        paste_character(value);
    }
}

void TuiRepeater::apply_document() {
    const PacketDraft* draft = selected_draft();

    if (!draft || !document.matches(*draft)) {
        document.message = community_messages().text("tui.repeater.draft_changed_while_editing_cancel_and_reopen_its_current_2");
        return;
    }

    const auto payload = document.apply();

    if (!payload) {
        document.message = payload.error();
        return;
    }

    if (!change_selected(DraftAction::Edit, *payload)) {
        document.message = message;
        return;
    }

    document.cancel();
}

void TuiRepeater::send_selected() {
    if (!session || !selected || !access.send) {
        message = community_messages().text("tui.repeater.select_a_draft_in_an_active_connection");
        return;
    }

    if (!send_ready) {
        message = community_messages().text("tui.repeater.sending_is_unavailable_for_this_connection_you_can_still");
        return;
    }

    const auto sent = access.send(*session, *selected);

    if (!sent) {
        message = sent.error();
    } else {
        message.clear();
    }

    reload();
}

expected<vector<byte>, string> parse_draft_hex(string_view text) {
    if (text == "-") {
        return vector<byte>{};
    }

    if (text.empty() || text.size() > MAXIMUM_HEX_INPUT_CHARACTERS) {
        return unexpected(community_messages().text("tui.repeater.use_complete_hex_byte_pairs_max_64_kib_or"));
    }

    return decode_hex(text, MAXIMUM_HEX_INPUT_CHARACTERS / 2, true);
}

}
