#include "ui/TuiRepeater.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::find_if;
using std::min;
using std::move;
using std::nullopt;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::unexpected;
using std::vector;

namespace {
string hex_payload(const vector<byte>& payload) {
    ostringstream text;
    for (const auto value : payload) text << std::hex << std::setfill('0') << std::setw(2) << std::to_integer<unsigned int>(value);
    return payload.empty() ? "-" : text.str();
}

vector<string> wrap(string_view text, size_t width) {
    vector<string> lines;
    while (!text.empty()) {
        const size_t count = min(width, min(text.size(), text.find('\n')));
        lines.emplace_back(text.substr(0, count));
        text.remove_prefix(count);
        if (!text.empty() && text.front() == '\n') text.remove_prefix(1);
    }
    return lines;
}
}

expected<vector<byte>, string> parse_draft_hex(string_view text) {
    if (text == "-") return vector<byte>{};
    if (text.empty() || text.size() % 2 != 0 || text.size() > 131072) return unexpected("Use complete hex byte pairs (max 64 KiB), or - for an empty payload.");
    vector<byte> result;
    result.reserve(text.size() / 2);
    for (size_t index = 0; index < text.size(); index += 2) {
        unsigned int value = 0;
        const auto parsed = std::from_chars(text.data() + index, text.data() + index + 2, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + index + 2) return unexpected("Payload contains an invalid hexadecimal byte.");
        result.push_back(static_cast<byte>(value));
    }
    return result;
}

TuiRepeater::TuiRepeater(DraftWorkspaceAccess access) : access(move(access)) {}

const PacketDraft* TuiRepeater::selected_draft() const {
    const auto found = find_if(workspace.drafts.begin(), workspace.drafts.end(), [this](const auto& draft) { return selected && draft.id == *selected; });
    return found == workspace.drafts.end() ? nullptr : &*found;
}

void TuiRepeater::cancel_input() {
    document.cancel();
    editing = false;
    editing_field = false;
    confirming = false;
    input.clear();
}

std::optional<PacketHistoryEntry> TuiRepeater::inspection_packet() const {
    const auto* draft = selected_draft();
    if (!draft) return {};
    return PacketHistoryEntry{draft->source_sequence, draft->context, draft->packet, false};
}

std::optional<PacketDraft> TuiRepeater::inspection_draft() const {
    const auto* draft = selected_draft();
    return draft ? std::optional<PacketDraft>(*draft) : nullopt;
}

bool TuiRepeater::input_active() const {
    return editing || confirming || document.active;
}

void TuiRepeater::close() {
    cancel_input();
    access = {};
    workspace = {};
}

void TuiRepeater::reload() {
    workspace = session && access.snapshot ? access.snapshot(*session) : DraftWorkspaceSnapshot{};
    if (!selected_draft()) {
        selected = workspace.drafts.empty() ? nullopt : std::optional(workspace.drafts.front().id);
        cancel_input();
        detail_offset = 0;
    }
}

void TuiRepeater::refresh(std::optional<std::uint64_t> current_session) {
    if (session != current_session) {
        cancel_input();
        workspace = {};
        selected.reset();
        detail_offset = 0;
        comparing = false;
        message = session ? "Session changed; pending edit/send cancelled." : "";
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
    if (workspace.drafts.empty() || input_active()) return;
    const auto* draft = selected_draft();
    const auto index = draft ? draft - workspace.drafts.data() : 0;
    const auto next = std::clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(workspace.drafts.size() - 1));
    selected = workspace.drafts[static_cast<size_t>(next)].id;
    detail_offset = 0;
}

void TuiRepeater::scroll(int offset) {
    detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, 4096LL));
}

void TuiRepeater::execute(DraftAction action, vector<byte> payload, string expression) {
    if (!session || !selected || !access.command) {
        message = "Select a draft in an active session.";
        return;
    }
    message = access.command(*session, {action, *selected, move(payload), move(expression)});
    reload();
}

void TuiRepeater::escape(string_view sequence) { document.escape(sequence); }

void TuiRepeater::paste_character(unsigned char value) {
    if (document.active) { document.paste(value); return; }
    if (editing && value >= 32 && value <= 126) key(value);
}

void TuiRepeater::key(unsigned char value) {
    if (document.active) {
        if (value == 19 && document.editing) {
            const auto* draft = selected_draft();
            if (!draft || !document.matches(*draft)) { document.message = "Draft changed while editing; cancel and reopen its current value."; return; }
            const auto payload = document.apply();
            if (!payload) { document.message = payload.error(); return; }
            execute(DraftAction::Edit, *payload);
            const auto* updated = selected_draft();
            if (updated && updated->packet.payload == *payload) document.cancel();
            else document.message = message;
        } else document.key(value);
        return;
    }
    if (value == 27) {
        cancel_input();
        return;
    }
    if (confirming) {
        if (value == '\r' || value == '\n') {
            confirming = false;
            execute(DraftAction::Send);
        }
        return;
    }
    if (editing) {
        if (value == '\r' || value == '\n') {
            if (editing_field) execute(DraftAction::EditField, {}, input);
            else {
                const auto payload = parse_draft_hex(input);
                if (!payload) message = payload.error();
                else execute(DraftAction::Edit, *payload);
            }
            cancel_input();
        } else if (value == 21) input.clear();
        else if (value == 127 || value == 8) {
            if (!input.empty()) input.pop_back();
        } else if (value >= 32 && value <= 126) {
            if (input.size() < (editing_field ? size_t{8192} : size_t{131072})) input.push_back(static_cast<char>(value));
            else message = editing_field ? "Field edit limit reached (8192 characters)." : "Hex editor limit reached (64 KiB).";
        }
        return;
    }
    const auto* draft = selected_draft();
    if (!draft) {
        message = "No draft selected. F1 opens packets; n creates a draft.";
        return;
    }
    if (value == 'J') document.open(*draft);
    else if (value == 'E') {
        input.clear();
        editing = editing_field = true;
    } else if (value == 'e') {
        input = hex_payload(draft->packet.payload);
        editing = true;
    } else if (value == 's') confirming = true;
    else if (value == 'c') {
        comparing = !comparing;
        detail_offset = 0;
    } else if (value == 'r') execute(DraftAction::Reset);
    else if (value == 'x') execute(DraftAction::Delete);
}

vector<string> TuiRepeater::render(vector<string> screen, size_t columns) const {
    if (document.active) return document.render(move(screen), columns);
    if (columns < 80 || screen.size() < 20) return screen;
    const size_t width = min(columns - 1, size_t{199});
    const size_t left_width = width / 2;
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = screen.size() - 8;
    std::fill(screen.begin(), screen.end(), "");
    screen[0] = "Repeater | editing stays local";
    screen[1] = "Session " + (session ? to_string(*session) : "none");
    screen[2] = "Drafts: " + to_string(workspace.drafts.size()) + "/32 | retained until this session closes";
    screen[3] = "Send: none | s then Enter sends once";
    const auto* draft = selected_draft();
    string detail = "No drafts. F1 opens packets; n creates a draft.";
    size_t index = 0;
    if (draft) {
        index = static_cast<size_t>(draft - workspace.drafts.data());
        detail = "Draft " + to_string(draft->id) + " | source " + to_string(draft->source_sequence) + "\n" + (draft->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | protocol " + to_string(draft->context.protocol_version) + " | ID " + to_string(draft->packet.identifier) + "\n";
        if (comparing) {
            const MinecraftPacket original{draft->packet.identifier, draft->original_payload};
            detail += "Original:\n" + describe_packet(original, draft->context) + "\nEdited:\n" + describe_packet(draft->packet, draft->context) + "\n" + compare_packet_payloads(draft->original_payload, draft->packet.payload);
        } else detail += describe_packet(draft->packet, draft->context);
        const auto sent = find_if(workspace.sends.rbegin(), workspace.sends.rend(), [draft](const auto& send) { return send.draft_id == draft->id; });
        if (sent != workspace.sends.rend()) screen[3] = "Send " + to_string(sent->sequence) + ": " + (!sent->written ? "queued" : *sent->written ? "written to socket" : "failed: " + sent->error) + " | acceptance unknown";
    }
    const auto details = wrap(detail, right_width);
    const size_t start = min(detail_offset, details.size() > body_rows ? details.size() - body_rows : 0);
    auto pane = [left_width, right_width](string_view left, string_view right) {
        auto text = terminal_text(left, left_width);
        text.resize(left_width, ' ');
        return text + " | " + terminal_text(right, right_width);
    };
    screen[4] = pane("DRAFTS (j/k select)", comparing ? "COMPARE ([ ] scroll)" : "EDITED PACKET ([ ] scroll)");
    const size_t first = index >= body_rows ? index - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        string left;
        if (first + row < workspace.drafts.size()) {
            const auto& item = workspace.drafts[first + row];
            left = string(selected == item.id ? "> " : "  ") + to_string(item.id) + " " + (item.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + to_string(item.packet.payload.size()) + "B " + packet_name(item.packet, item.context);
        }
        screen[5 + row] = pane(left, start + row < details.size() ? details[start + row] : "");
    }
    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = "e hex | E field | J document | u bytes | c compare";
    screen.back() = "s send | r reset | x delete | M mutations | Tab session | Esc packets";
    if (editing) {
        const string prefix = editing_field ? "Field path=value: " : "Hex (Ctrl+U clear): ";
        const size_t available = width - prefix.size();
        screen[screen.size() - 2] = prefix + input.substr(input.size() > available ? input.size() - available : 0);
        screen.back() = editing_field ? "Enter saves | Esc cancels | Ctrl+U clears | Strings use JSON quotes" : "Enter saves locally | Esc cancels | Backspace deletes | - means empty payload";
    } else if (confirming && draft) {
        screen[screen.size() - 2] = "SEND draft " + to_string(draft->id) + " to " + (draft->context.direction == PacketDirection::ClientToServer ? "server" : "client") + " in session " + to_string(*session) + "?";
        screen.back() = "Enter sends once | Esc cancels | Minecraft acceptance is not confirmed";
    }
    for (auto& line : screen) line = terminal_text(line, width);
    return screen;
}

}
