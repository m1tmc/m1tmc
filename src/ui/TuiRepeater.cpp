#include "ui/TuiRepeater.hpp"
#include "ui/TuiLayout.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketHex.hpp"
#include "codec/Hex.hpp"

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

TuiRepeater::TuiRepeater(DraftWorkspaceAccess access) : access(move(access)) {}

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
            message = "Session changed; pending edit/send cancelled.";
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
        message = "Select a draft in an active session.";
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
        message = "Select a draft in an active session.";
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
            if (!change_selected(DraftAction::EditField, {}, input)) {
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
            input.clear();
            text_input.reset();
            input_mode = InputMode::FieldEdit;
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
    detail << "Draft " << draft.id << " | source " << draft.source_sequence << '\n';
    detail << direction << " | protocol " << context.protocol_version << " | ID " << draft.packet.identifier << '\n';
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
        return "Send " + to_string(send.sequence) + ": " + status + " | acceptance unknown";
    }
    return "Send: none | s then Enter sends once";
}

void TuiRepeater::scroll_to(size_t offset) {
    detail_offset = offset;
}

TuiPage TuiRepeater::render(size_t rows, size_t columns) const {
    if (document.active) {
        return document.render(rows, columns);
    }
    TuiPage page;
    page.title = "Repeater | editing stays local";
    page.status = {"Session " + (session ? to_string(*session) : "none"), "Drafts: " + to_string(workspace.drafts.size()) + "/32 | retained until this session closes"};
    page.primary.title = "DRAFTS";
    page.primary.wrap = false;
    page.primary.selectable = true;
    for (size_t index = 0; index < workspace.drafts.size(); ++index) {
        const auto& item = workspace.drafts[index];
        string direction = "s2c";
        if (item.context.direction == PacketDirection::ClientToServer) {
            direction = "c2s";
        }
        page.primary.lines.push_back(to_string(item.id) + ' ' + direction + ' ' + to_string(item.packet.payload.size()) + "B " + packet_name(item.packet, item.context));
        if (selected == item.id) {
            page.primary.selected = index;
        }
    }
    page.secondary.title = comparing ? "COMPARE" : "EDITED PACKET";
    page.secondary.offset = detail_offset;
    const auto* draft = selected_draft();
    if (draft) {
        page.status.push_back(describe_send(draft->id));
        page.secondary.lines = wrap_terminal_lines(describe_draft(*draft), std::max(size_t{1}, columns / 2 - 2));
    } else {
        page.secondary.lines = {"No drafts. Open packets and create a draft with n."};
    }
    page.message = message;
    page.shortcuts = {"j/k select | [ ] details | Tab session | Esc packets"};
    page.actions = {{"e Hex", 'e'}, {"E Field", 'E'}, {"J Document", 'J'}, {"u Bytes", 'u'}, {"c Compare", 'c'}, {"s Send", 's'}, {"r Reset", 'r'}, {"x Delete", 'x'}, {"M Mutations", 'M'}};
    for (auto& action : page.actions) {
        action.enabled = draft != nullptr;
    }
    if (input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit) {
        string label = "Hex (Ctrl+U clear): ";
        if (input_mode == InputMode::FieldEdit) {
            label = "Field path=value: ";
        }
        const size_t available = columns > label.size() ? columns - label.size() : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.shortcuts = {"Enter saves locally | Esc cancels | Ctrl+U clears | Strings use JSON quotes"};
        page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (input_mode == InputMode::SendConfirmation && draft) {
        const string target = draft->context.direction == PacketDirection::ClientToServer ? "server" : "client";
        page.prompt = "SEND draft " + to_string(draft->id) + " to " + target + " in session " + to_string(*session) + "?";
        page.shortcuts = {"Enter sends once | Esc cancels | Minecraft acceptance is not confirmed"};
        page.actions = {{"Enter Send once", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    return page;
}

}
