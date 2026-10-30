// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiRepeater.hpp"

#include "codec/Hex.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "ui/components/TuiLayout.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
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
    field_source.reset();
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

void TuiRepeater::reload() {
    if (session && access.snapshot) {
        workspace = access.snapshot(*session);
    } else {
        workspace = {};
    }
    if (selected_draft()) {
        return;
    }

    selected.reset();
    if (!workspace.drafts.empty()) {
        selected = workspace.drafts.front().id;
    }
    cancel_input();
    detail_offset = 0;
}

void TuiRepeater::refresh(optional<uint64_t> current_session) {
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

    const auto sent = access.send(*session, *selected);
    if (!sent) {
        message = sent.error();
    } else {
        message = "Send " + to_string(*sent) + " queued. Minecraft acceptance is not confirmed.";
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
        if (input_mode == InputMode::FieldEdit) {
            const auto* draft = selected_draft();
            if (!draft || !field_source || draft->id != field_source->id || draft->packet.identifier != field_source->packet.identifier ||
                draft->packet.payload != field_source->packet.payload || draft->context.protocol_version != field_source->context.protocol_version ||
                draft->context.state != field_source->context.state || draft->context.direction != field_source->context.direction ||
                selected_field >= fields.fields.size()) {
                message = "Draft changed while choosing a field. Cancel and reopen Edit field.";
                return;
            }
            const auto& field = fields.fields[selected_field];
            const bool text = field.encoding && (field.encoding->kind == "string" || field.encoding->kind == "nbt_string");
            const auto value = text ? nlohmann::json(input).dump() : input;
            if (!change_selected(DraftAction::EditField, {}, field.path + "=" + value)) {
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
                input = field.value;
                if (field.encoding->kind == "string" || field.encoding->kind == "nbt_string") {
                    const auto text = read_packet_document(field_source->packet, field_source->context, field.path);
                    if (!text) {
                        message = text.error();
                        return;
                    }
                    const auto decoded = nlohmann::json::parse(text->text, nullptr, false);
                    if (text->format == PacketDocumentFormat::Json) {
                        input = text->text;
                    } else if (decoded.is_string()) {
                        input = decoded.get<string>();
                    } else {
                        message = "This string requires the typed document editor (J).";
                        return;
                    }
                } else {
                    for (const auto& [number, label] : field.encoding->choices) {
                        if (field.value == label + " (" + number + ")") {
                            input = label;
                        }
                    }
                }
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
        case 'E':
            fields = make_packet_field_map(draft->packet, draft->context);
            if (fields.status != StructuredDecodeStatus::Complete || fields.fields.empty()) {
                message = fields.status == StructuredDecodeStatus::Malformed
                    ? "Payload is incomplete or invalid. Create a valid catalog template or use a complete captured packet."
                    : "No complete structured layout is available. Supported raw edits remain in e Edit hex.";
                break;
            }
            field_source = *draft;
            selected_field = 0;
            input_mode = InputMode::FieldSelection;
            message = "Choose a field, then enter its value. Nothing sent.";
            break;
        case 'e':
            input = draft->packet.payload.empty() ? "-" : encode_packet_hex(draft->packet.payload);
            text_input.reset();
            input_mode = InputMode::HexEdit;
            break;
        case 's':
            input_mode = InputMode::SendConfirmation;
            break;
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

string TuiRepeater::describe_draft(const PacketDraft& draft) const {
    const PacketContext& context = draft.context;
    const string_view direction = context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    ostringstream detail;
    detail << "Draft " << draft.id;
    if (draft.source_sequence == 0) {
        detail << " | local template (no source packet)\nPlaceholder values require review before sending.\n";
    } else {
        detail << " | source packet #" << draft.source_sequence << '\n';
    }
    detail << "Destination: " << (context.direction == PacketDirection::ClientToServer ? "server" : "client") << " (" << direction << ") | Protocol "
           << context.protocol_version << '\n';
    detail << "Payload: " << draft.packet.payload.size() << " bytes | "
           << (draft.packet.payload == draft.original_payload ? "matches the original" : "locally edited") << '\n';
    if (comparing) {
        const MinecraftPacket original{draft.packet.identifier, draft.original_payload};
        detail << "Original:\n" << describe_packet(original, context);
        detail << "\nEdited:\n" << describe_packet(draft.packet, context) << '\n';
        detail << compare_packet_payloads(draft.original_payload, draft.packet.payload);
    } else {
        detail << describe_packet(draft.packet, context);
    }
    return detail.str();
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
    page.resizable = true;
    page.title = "Repeater | " + to_string(workspace.drafts.size()) + " local drafts";
    page.status = connection_status.empty() ? vector<string>{session ? "Current connection" : "No connection"} : connection_status;
    page.primary.title = "Local drafts";
    page.primary.wrap = false;
    page.primary.selectable = true;
    for (size_t index = 0; index < workspace.drafts.size(); ++index) {
        const auto& item = workspace.drafts[index];
        string direction = "s2c";
        if (item.context.direction == PacketDirection::ClientToServer) {
            direction = "c2s";
        }
        const string state = item.packet.payload == item.original_payload ? (item.source_sequence == 0 ? "template" : "original") : "edited";
        const auto name = packet_name(item.packet, item.context);
        page.primary.lines.push_back(to_string(item.id) + " [" + state + "] " + direction + ' ' + to_string(item.packet.payload.size()) + "B " + name);
        tui_highlight_packet(page.primary, index, name);
        if (selected == item.id) {
            page.primary.selected = index;
        }
    }
    page.stacked = columns < 110;
    page.primary_columns = columns / 3;
    page.secondary.title = comparing ? "Original vs edited" : "Selected draft";
    page.secondary.offset = detail_offset;
    const auto* draft = selected_draft();
    if (draft) {
        const auto send = describe_send(draft->id);
        if (!send.empty()) {
            page.status.push_back(send);
        }
        page.secondary.lines = wrap_terminal_lines(describe_draft(*draft), 4096);
    } else {
        page.primary.lines = {"No drafts in this session."};
        page.primary.selectable = false;
        page.secondary.lines = {"Create an editable packet snapshot:", "1. Open F1 Packets and select a packet.", "2. Choose n New draft.",
            "3. Edit here; s then Enter sends once.", "Drafts stay in memory and expire with their session."};
    }
    page.message = message;
    page.shortcuts = {"Edits stay local | Arrows select | { } details | Esc back"};
    page.actions = {{"E Fields", 'E'}, {"e Hex", 'e'}, {"J Document", 'J'}, {"u Bytes", 'u'}, {comparing ? "c Show edited" : "c Compare", 'c'},
        {"s Send once", 's'}, {"r Reset", 'r'}, {"x Delete", 'x'}, {"M Mutations", 'M'}};
    for (auto& action : page.actions) {
        action.enabled = draft != nullptr;
    }
    if (!draft) {
        page.actions = {{"v Open packets", 'v'}};
    }
    if (input_mode == InputMode::FieldSelection) {
        page.primary.title = "Packet fields | Enter selects a field";
        page.primary.lines.clear();
        page.primary.highlights.clear();
        page.secondary.offset = 0;
        page.primary.selected = selected_field;
        page.primary.selectable = true;
        for (const auto& field : fields.fields) {
            const bool writable = field.encoding && !packet_field_value_type(*field.encoding).empty();
            page.primary.lines.push_back(field.path + " = " + field.value + (writable ? "" : " [read-only]"));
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
        page.actions = {{"Enter Edit value", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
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
        page.prompt = "SEND draft " + to_string(draft->id) + " to " + target + " on the current connection?";
        page.shortcuts = {"Enter sends once | Esc cancels | Minecraft acceptance is not confirmed"};
        page.actions = {{"Enter Send once", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size()), size_t{8}, std::max(size_t{1}, panel_rows / 2)});
    return page;
}

}
