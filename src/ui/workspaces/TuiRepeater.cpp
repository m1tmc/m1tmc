// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiRepeater.hpp"
#include "ui/components/TuiFieldInput.hpp"

#include "codec/Hex.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "ui/components/TuiLayout.hpp"

#include <nlohmann/json.hpp>
#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::clamp;
using std::expected;
using std::move;
using std::nullopt;
using std::optional;
using std::ostringstream;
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

expected<vector<byte>, string> parse_draft_hex(string_view text) {
    if (text == "-") {
        return vector<byte>{};
    }
    if (text.empty() || text.size() > MAXIMUM_HEX_INPUT_CHARACTERS) {
        return unexpected("Use complete hex byte pairs (max 64 KiB), or - for an empty payload.");
    }

    return decode_hex(text, MAXIMUM_HEX_INPUT_CHARACTERS / 2, true);
}

TuiRepeater::TuiRepeater(DraftWorkspaceAccess access) : access(move(access)) {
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

void TuiRepeater::cancel_input() {
    document.cancel();
    input_mode = InputMode::None;
    fields = {};
    input_source.reset();
    input.clear();
    text_input.reset();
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

bool TuiRepeater::input_active() const {
    return input_mode != InputMode::None || document.active;
}

void TuiRepeater::close() {
    cancel_input();
    access = {};
    workspace = {};
}

bool TuiRepeater::reviewed_draft_matches() const {
    const auto* draft = selected_draft();
    return draft && input_source && draft->id == input_source->id && draft->source_sequence == input_source->source_sequence &&
        draft->packet.identifier == input_source->packet.identifier && draft->packet.payload == input_source->packet.payload &&
        draft->original_payload == input_source->original_payload && draft->context.protocol_version == input_source->context.protocol_version &&
        draft->context.state == input_source->context.state && draft->context.direction == input_source->context.direction;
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
            message = "Draft changed; pending send cancelled. Review the current payload.";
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

void TuiRepeater::refresh(optional<uint64_t> current_session, bool ready) {
    send_ready = ready;
    if (!send_ready && input_mode == InputMode::SendConfirmation) {
        cancel_input();
        message = "Connection is no longer ready; pending send cancelled.";
    }
    if (session != current_session) {
        cancel_input();
        workspace = {};
        selected.reset();
        detail_offset = 0;
        comparing = false;
        message.clear();
        if (session) {
            message = "Connection changed; pending edit/send cancelled.";
        }
        session = current_session;
    }
    reload();
}

void TuiRepeater::create(const PacketHistoryEntry& entry) {
    if (!session || !access.create) {
        message = "No active draft workspace.";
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
    message = "Created draft " + to_string(*created) + ". Nothing sent.";
    reload();
}

void TuiRepeater::move_selection(int offset) {
    if (input_mode == InputMode::FieldSelection) {
        selected_field = static_cast<size_t>(
            clamp(static_cast<long long>(selected_field) + offset, 0LL, fields.fields.empty() ? 0LL : static_cast<long long>(fields.fields.size() - 1)));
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

bool TuiRepeater::change_selected(DraftAction action, vector<byte> payload, string expression) {
    if (!session || !selected || !access.change) {
        message = "Select a draft in an active connection.";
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
            message = "Draft updated. Nothing sent.";
            break;
        case DraftAction::EditField:
            message = "Field updated. Nothing sent.";
            break;
        case DraftAction::Reset:
            message = "Draft restored to its original payload. Nothing sent.";
            break;
        case DraftAction::Delete:
            message = "Draft deleted.";
            break;
    }
    reload();
    return true;
}

void TuiRepeater::send_selected() {
    if (!session || !selected || !access.send) {
        message = "Select a draft in an active connection.";
        return;
    }

    if (!send_ready) {
        message = "Sending is unavailable for this connection. Local editing sends nothing.";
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

void TuiRepeater::apply_document() {
    const PacketDraft* draft = selected_draft();
    if (!draft || !document.matches(*draft)) {
        document.message = "Draft changed while editing; cancel and reopen its current value.";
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

bool TuiRepeater::place_document_cursor(size_t line, size_t column) {
    return document.place_cursor(line, column);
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

void TuiRepeater::edit_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (!text_input.ready()) {
            message = text_input.error();
            return;
        }
        reload();
        if (!reviewed_draft_matches()) {
            message = "Draft changed while editing. Cancel and reopen its current value.";
            return;
        }
        if (input_mode == InputMode::FieldEdit) {
            if (selected_field >= fields.fields.size()) {
                message = "Draft changed while choosing a field. Cancel and reopen Edit field.";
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
                    message = "This structural or opaque field has no supported encoder. Choose an editable field.";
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
        message = "No draft selected. F1 opens packets; n creates a draft.";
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
                    ? "Payload is incomplete or invalid. Create a valid catalog template or use a complete captured packet."
                    : "No complete structured layout is available. Supported raw edits remain in e Edit hex.";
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
                message = "Sending is unavailable for this connection. Local editing sends nothing.";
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

string TuiRepeater::describe_send(uint64_t id) const {
    for (auto entry = workspace.sends.rbegin(); entry != workspace.sends.rend(); ++entry) {
        const DraftSendStatus& send = *entry;
        if (send.draft_id != id) {
            continue;
        }
        string status;
        if (!send.written.has_value()) {
            status = "queued";
        } else if (*send.written) {
            status = "written to socket";
        } else {
            status = "failed: " + send.error;
        }
        return "Last send #" + to_string(send.sequence) + ": " + status + " | acceptance unknown";
    }
    return {};
}

void TuiRepeater::scroll_to(size_t offset) {
    detail_offset = offset;
}

TuiPage TuiRepeater::render(size_t rows, size_t columns, const vector<string>& connection_status) const {
    if (document.active) {
        return document.render(rows, columns);
    }
    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.title = "Repeater | " + to_string(workspace.drafts.size()) + " local drafts";
    page.status = connection_status.empty() ? vector<string>{session ? "Current connection" : "No connection"} : connection_status;
    page.primary.title = "Local drafts";
    size_t id_columns = 6;
    for (const auto& draft : workspace.drafts) {
        id_columns = std::max(id_columns, to_string(draft.id).size() + 1);
    }
    page.primary.heading = "DRAFT" + string(id_columns - 5, ' ') + "STATE      DIR   SIZE  PACKET";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    for (size_t index = 0; index < workspace.drafts.size(); ++index) {
        const auto& item = workspace.drafts[index];
        const string direction = item.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
        const string state = item.packet.payload == item.original_payload ? (item.source_sequence == 0 ? "[template]" : "[original]") : "[edited]";
        const auto name = packet_name(item.packet, item.context);
        ostringstream row;
        row << std::left << std::setw(static_cast<int>(id_columns)) << item.id << std::setw(11) << state << direction << ' ' << std::right << std::setw(5)
            << item.packet.payload.size() << "B " << name;
        page.primary.lines.push_back(row.str());
        page.primary.styles.push_back({{id_columns, state.size(), state == "[edited]" ? TuiTone::Overlap : TuiTone::Muted}});
        tui_highlight_packet(page.primary, index, name);
        if (selected == item.id) {
            page.primary.selected = index;
        }
    }
    page.stacked = columns < 110;
    size_t list_columns = page.primary.heading.size() + 4;
    for (const auto& line : page.primary.lines) {
        list_columns = std::max(list_columns, static_cast<size_t>(ftxui::string_width(line)) + 4);
    }
    page.primary_columns = std::min(columns / 2, list_columns);
    const auto* draft = selected_draft();
    bool send_available = false;
    if (draft) {
        const auto encoded = encode_injected_packet(draft->packet, draft->context, nullopt);
        send_available = send_ready && access.send && encoded.has_value();
        const bool modified = draft->packet.payload != draft->original_payload;
        page.status.push_back("Draft #" + to_string(draft->id) + " | Session #" + to_string(session.value_or(0)) +
            (modified ? " | Modified locally" : " | Unchanged") + (send_available ? " | Ready to review send" : " | Send unavailable"));
        if (!encoded) {
            page.status.push_back("Payload: " + encoded.error());
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status_tones.back() = TuiTone::Error;
        }
        page.secondary = comparing ? tui_packet_comparison({draft->packet.identifier, draft->original_payload}, draft->packet, draft->context)
                                   : tui_packet_details(draft->packet, draft->context);
        if (!comparing) {
            page.secondary.title = "Selected draft";
        }
        page.secondary.offset = detail_offset;
        ostringstream source;
        source << (draft->source_sequence == 0 ? "Local template | review placeholders" : "Source packet #" + to_string(draft->source_sequence)) << " | "
            << (draft->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << std::hex << draft->packet.identifier
            << " | protocol " << std::dec << draft->context.protocol_version;
        page.status.push_back(source.str());
        const auto send = describe_send(draft->id);
        if (!send.empty()) {
            page.status_tones.resize(page.status.size(), TuiTone::Muted);
            page.status.push_back(send);
            page.status_tones.push_back(send.find(": failed:") != string::npos ? TuiTone::Error : send.find(": queued") != string::npos ? TuiTone::Modified : TuiTone::Value);
        }
    } else {
        page.primary.title = "Create a local draft";
        page.primary.heading.clear();
        page.primary.lines = {session ? "No local drafts for this connection." : "No active Minecraft connection.", "Choose a packet or catalog template in Packets."};
        page.primary.selectable = false;
        page.primary.compact = true;
        page.resizable = false;
    }
    page.message = message;
    page.message_tone = input_active() && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {"Edits stay local | Arrows select | { } details | Esc back"};
    page.actions = {{"Enter Fields", '\r'}, {"e Hex", 'e'}, {"J Document", 'J'}, {"u Bytes", 'u'}, {comparing ? "c Show edited" : "c Compare", 'c', true, comparing},
        {"s Send once", 's', send_available, false, false, true}, {"r Reset", 'r', draft && draft->packet.payload != draft->original_payload}, {"x Delete", 'x', true, false, true}, {"M Packet experiments", 'M'}};
    if (!draft) {
        page.actions = {{"v Open packets", 'v'}};
        page.shortcuts.clear();
    }
    if (input_mode == InputMode::FieldSelection || input_mode == InputMode::FieldEdit) {
        page.primary.title = "Packet fields";
        page.primary.heading.clear();
        page.primary.packet_labels.clear();
        page.primary.styles.clear();
        page.primary.lines.clear();
        page.primary.highlights.clear();
        page.secondary.offset = 0;
        page.primary.selected = selected_field;
        page.primary.selectable = true;
        page.primary.list_key = "fields";
        page.primary.list_generation = draft->id;
        for (const auto& field : fields.fields) {
            const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
            page.primary.lines.push_back(terminal_text(field.path, 1024) + " = " + terminal_text(field.value, 1024) + (writable ? "" : " [read-only]"));
            const auto value = page.primary.lines.back().find(" = ");
            page.primary.styles.push_back({{0, value, writable ? TuiTone::Field : TuiTone::Muted},
                {value + 3, page.primary.lines.back().size() - value - 3, writable ? TuiTone::Value : TuiTone::Muted}});
        }
        const auto& field = fields.fields[selected_field];
        page.secondary.lines = {"Field: " + field.path, "Type: " + field.type, "Current value: " + field.value};
        if (field.encoding) {
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " (" + number + ")");
            }
            if (packet_field_value_type(*field.encoding) == "boolean") {
                page.secondary.lines.push_back("Values: true or false");
            }
        }
        const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
        page.actions = {{"Enter Edit value", '\r', writable}, {"u Bytes", 'u'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {"Arrows select a field | Enter edits its value | Strings do not require quotes"};
    }
    if (input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit) {
        string label = "Hex (Ctrl+U clear): ";
        if (input_mode == InputMode::FieldEdit) {
            label = "Set " + fields.fields[selected_field].path + " = ";
        }
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.shortcuts = {"Enter saves locally | Esc cancels | Ctrl+U clears | Enter string text without quotes"};
        page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (input_mode == InputMode::SendConfirmation && draft) {
        const string target = draft->context.direction == PacketDirection::ClientToServer ? "server" : "client";
        page.prompt = "SEND draft " + to_string(draft->id) + " to " + target + " on session #" + to_string(session.value_or(0)) + "?";
        page.shortcuts = {"Enter sends once | Esc cancels | Minecraft acceptance is not confirmed"};
        page.actions = {{"Enter Send once", '\r', true, false, true}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size() + !page.primary.heading.empty()), std::max(size_t{1}, panel_rows / 3)});
    return page;
}

}
