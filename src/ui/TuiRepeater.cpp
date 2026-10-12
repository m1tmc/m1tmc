#include "ui/TuiRepeater.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketHex.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::clamp;
using std::expected;
using std::errc;
using std::fill;
using std::from_chars;
using std::min;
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
    if (text.empty() || text.size() % 2 != 0 || text.size() > MAXIMUM_HEX_INPUT_CHARACTERS) {
        return unexpected("Use complete hex byte pairs (max 64 KiB), or - for an empty payload.");
    }

    vector<byte> result;
    result.reserve(text.size() / 2);
    for (size_t index = 0; index < text.size(); index += 2) {
        unsigned int value = 0;
        const auto parsed = from_chars(text.data() + index, text.data() + index + 2, value, 16);
        if (parsed.ec != errc{} || parsed.ptr != text.data() + index + 2) {
            return unexpected("Payload contains an invalid hexadecimal byte.");
        }
        result.push_back(static_cast<byte>(value));
    }
    return result;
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

void TuiRepeater::paste_character(unsigned char value) {
    if (document.active) {
        document.paste(value);
        return;
    }
    const bool editing = input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit;
    if (editing && value >= ' ' && value <= '~') {
        key(value);
    }
}

void TuiRepeater::edit_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (input_mode == InputMode::FieldEdit) {
            change_selected(DraftAction::EditField, {}, input);
        } else {
            const auto payload = parse_draft_hex(input);
            if (!payload) {
                message = payload.error();
            } else {
                change_selected(DraftAction::Edit, *payload);
            }
        }
        cancel_input();
        return;
    }
    if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        return;
    }
    if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (!input.empty()) {
            input.pop_back();
        }
        return;
    }
    if (value < ' ' || value > '~') {
        return;
    }

    const bool field_edit = input_mode == InputMode::FieldEdit;
    const size_t limit = field_edit ? MAXIMUM_FIELD_EDIT_CHARACTERS : MAXIMUM_HEX_INPUT_CHARACTERS;
    if (input.size() >= limit) {
        message = field_edit ? "Field edit limit reached (8192 characters)." : "Hex editor limit reached (64 KiB).";
        return;
    }
    input.push_back(static_cast<char>(value));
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
            input_mode = InputMode::FieldEdit;
            break;
        case 'e':
            input = draft->packet.payload.empty() ? "-" : encode_packet_hex(draft->packet.payload);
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

vector<string> TuiRepeater::render(vector<string> screen, size_t columns) const {
    if (document.active) {
        return document.render(move(screen), columns);
    }
    if (columns < MINIMUM_TERMINAL_COLUMNS || screen.size() < MINIMUM_TERMINAL_ROWS) {
        return screen;
    }

    const size_t width = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    const size_t left_width = width / 2;
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = screen.size() - 8;
    fill(screen.begin(), screen.end(), "");
    screen[0] = "Repeater | editing stays local";
    screen[1] = "Session " + (session ? to_string(*session) : "none");
    screen[2] = "Drafts: " + to_string(workspace.drafts.size()) + "/32 | retained until this session closes";
    screen[3] = "Send: none | s then Enter sends once";

    const PacketDraft* draft = selected_draft();
    string detail = "No drafts. F1 opens packets; n creates a draft.";
    size_t index = 0;
    if (draft) {
        index = static_cast<size_t>(draft - workspace.drafts.data());
        detail = describe_draft(*draft);
        screen[3] = describe_send(draft->id);
    }

    const auto details = wrap_terminal_lines(detail, right_width);
    const size_t start = min(detail_offset, details.size() > body_rows ? details.size() - body_rows : 0);
    const auto format_row = [left_width, right_width](string_view left, string_view right) {
        string text = terminal_text(left, left_width);
        text.resize(left_width, ' ');
        return text + " | " + terminal_text(right, right_width);
    };
    screen[4] = format_row("DRAFTS (j/k select)", comparing ? "COMPARE ([ ] scroll)" : "EDITED PACKET ([ ] scroll)");

    const size_t first = index >= body_rows ? index - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        string left;
        if (first + row < workspace.drafts.size()) {
            const PacketDraft& item = workspace.drafts[first + row];
            const string_view direction = item.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
            ostringstream label;
            label << (selected == item.id ? "> " : "  ") << item.id << ' ' << direction;
            label << ' ' << item.packet.payload.size() << "B " << packet_name(item.packet, item.context);
            left = label.str();
        }
        const string_view right = start + row < details.size() ? string_view(details[start + row]) : string_view{};
        screen[5 + row] = format_row(left, right);
    }

    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = "e hex | E field | J document | u bytes | c compare";
    screen.back() = "s send | r reset | x delete | M mutations | Tab session | Esc packets";
    if (input_mode == InputMode::HexEdit || input_mode == InputMode::FieldEdit) {
        string prefix = "Hex (Ctrl+U clear): ";
        screen.back() = "Enter saves locally | Esc cancels | Backspace deletes | - means empty payload";
        if (input_mode == InputMode::FieldEdit) {
            prefix = "Field path=value: ";
            screen.back() = "Enter saves | Esc cancels | Ctrl+U clears | Strings use JSON quotes";
        }
        const size_t available = width - prefix.size();
        screen[screen.size() - 2] = prefix + input.substr(input.size() > available ? input.size() - available : 0);
    } else if (input_mode == InputMode::SendConfirmation && draft) {
        const string_view target = draft->context.direction == PacketDirection::ClientToServer ? "server" : "client";
        screen[screen.size() - 2] = "SEND draft " + to_string(draft->id) + " to " + string(target) + " in session " + to_string(*session) + "?";
        screen.back() = "Enter sends once | Esc cancels | Minecraft acceptance is not confirmed";
    }
    for (string& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

}
