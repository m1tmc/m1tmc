#include "ui/TuiInterception.hpp"
#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketHex.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::hex;
using std::int32_t;
using std::istringstream;
using std::min;
using std::move;
using std::ostringstream;
using std::optional;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr int MAXIMUM_INTERCEPTION_DETAIL_LINES = 8192;
constexpr size_t MAXIMUM_HEX_EDIT_CHARACTERS = 256 * 1024;
constexpr size_t MAXIMUM_FIELD_EDIT_CHARACTERS = 8192;

string selector(PacketDirection direction, int32_t identifier) {
    ostringstream output;
    output << (direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << hex << identifier;
    return output.str();
}

}

TuiInterception::TuiInterception(InterceptionWorkspaceAccess access) : access(move(access)) {}

void TuiInterception::refresh(optional<uint64_t> next_session) {
    if (session != next_session) {
        cancel_input();
        session = next_session;
        rule = "c2s ";
        detail_offset = 0;
        described_sequence = 0;
        comparing = false;
        description.clear();
        message.clear();
    }
    reload();
}

void TuiInterception::reload() {
    workspace = session && access.snapshot ? access.snapshot(*session) : InterceptionSnapshot{};
    const auto sequence = workspace.held ? workspace.held->sequence : 0;
    if (confirmation && (!workspace.ready || confirmed_sequence != sequence || confirmed_revision != workspace.edit_revision || (sequence == 0 && !workspace.armed))) {
        confirmation.reset();
        message = "Interception changed; pending action cancelled. Review the current state.";
    }
    if (editing && *editing != InterceptionAction::Arm && (!workspace.ready || input_sequence != sequence || input_revision != workspace.edit_revision)) {
        cancel_input();
        message = "Held packet changed or expired; edit cancelled. Edits were not sent.";
    }
    if (sequence != described_sequence || described_revision != workspace.edit_revision || described_comparing != comparing) {
        described_sequence = sequence;
        detail_offset = 0;
        described_revision = workspace.edit_revision;
        described_comparing = comparing;
        description.clear();
        if (workspace.held) {
            const auto& original = workspace.held->packet;
            const auto& current = workspace.edited ? *workspace.edited : original;
            const auto& context = workspace.held->context;
            description = describe_packet(current, context);
            if (comparing) {
                description = "Original held packet:\n" + describe_packet(original, context) + "\nWorking copy:\n" + description + "\n" + compare_packet_payloads(original.payload, current.payload);
            }
        }
    }
}

void TuiInterception::open(const PacketHistoryEntry* selected) {
    visible = true;
    cancel_input();
    if (selected) {
        rule = selector(selected->context.direction, selected->packet.identifier) + " " + to_string(MAXIMUM_INTERCEPTION_TIMEOUT_MS);
    } else if (workspace.armed || workspace.held) {
        rule = selector(workspace.direction, workspace.identifier) + " " + to_string(MAXIMUM_INTERCEPTION_TIMEOUT_MS);
    }
    message = "a configures a one-shot rule. Nothing armed by opening this screen.";
}

string TuiInterception::summary() const {
    if (workspace.held) {
        return "HELD #" + to_string(workspace.held->sequence) + " | " + to_string(workspace.remaining_ms) + " ms";
    }
    if (workspace.armed) {
        return "ARMED " + selector(workspace.direction, workspace.identifier);
    }
    return {};
}

bool TuiInterception::input_active() const {
    return editing.has_value() || confirmation.has_value();
}

void TuiInterception::cancel_input() {
    editing.reset();
    confirmation.reset();
    input.clear();
    input_overflow = false;
}

void TuiInterception::close() {
    cancel_input();
    visible = false;
}

void TuiInterception::scroll(int offset) {
    detail_offset = static_cast<size_t>(clamp(static_cast<int>(detail_offset) + offset, 0, MAXIMUM_INTERCEPTION_DETAIL_LINES));
}
optional<PacketHistoryEntry> TuiInterception::inspection_packet() const {
    auto packet = workspace.held;
    if (packet && workspace.edited) {
        packet->packet = *workspace.edited;
    }
    return packet;
}

void TuiInterception::paste_character(unsigned char value) {
    size_t limit = MAXIMUM_INTERCEPTION_RULE_CHARACTERS;
    if (editing == InterceptionAction::Edit) {
        limit = MAXIMUM_HEX_EDIT_CHARACTERS;
    } else if (editing == InterceptionAction::EditField) {
        limit = MAXIMUM_FIELD_EDIT_CHARACTERS;
    }
    if (!editing || value < ' ' || value > '~') {
        return;
    }
    if (input.size() == limit || input_overflow) {
        input_overflow = true;
        message = "Input exceeds its limit. Ctrl+U clears it; Esc cancels. Nothing will be saved.";
        return;
    }
    input.push_back(static_cast<char>(value));
}

void TuiInterception::confirm(InterceptionAction action) {
    reload();
    if (!workspace.ready || !session || !access.command) {
        message = "Interception requires an active encrypted Play session with a supported protocol.";
        return;
    }
    if (action != InterceptionAction::Disable && !workspace.held) {
        message = "No packet is held. Arm a rule and generate matching traffic first.";
        return;
    }
    if (action == InterceptionAction::Disable && !workspace.armed && !workspace.held) {
        message = "Interception is already disabled.";
        return;
    }
    confirmed_sequence = workspace.held ? workspace.held->sequence : 0;
    confirmed_revision = workspace.edit_revision;
    confirmation = action;
}

void TuiInterception::apply_confirmation() {
    reload();
    if (!confirmation || !session || !access.command) {
        return;
    }
    InterceptionCommand command{*confirmation};
    command.sequence = confirmed_sequence;
    confirmation.reset();
    message = access.command(*session, command);
    reload();
}

void TuiInterception::apply_edit() {
    reload();
    if (!editing || !session || !access.command || input_overflow) {
        return;
    }
    InterceptionCommand command{*editing};
    command.sequence = input_sequence;
    if (*editing == InterceptionAction::Arm) {
        const auto parsed = parse_interception_rule(input);
        if (!parsed) {
            message = parsed.error();
            return;
        }
        command = *parsed;
        rule = input;
    } else if (*editing == InterceptionAction::Edit) {
        const auto payload = parse_packet_hex(input);
        if (!payload) {
            message = payload.error();
            return;
        }
        command.payload = *payload;
    } else {
        command.expression = input;
    }
    editing.reset();
    message = access.command(*session, command);
    reload();
    const bool unchanged = workspace.held && workspace.held->sequence == input_sequence && workspace.edit_revision == input_revision;
    if (command.action != InterceptionAction::Arm && unchanged) {
        editing = command.action;
    }
}

void TuiInterception::edit_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        apply_edit();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        input_overflow = false;
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (!input.empty()) {
            input.pop_back();
        }
    } else {
        paste_character(value);
    }
}

void TuiInterception::held_packet_key(unsigned char value) {
    reload();
    if (!workspace.ready || !workspace.held || !session || !access.command) {
        message = "No packet is held.";
        return;
    }
    if (value == 'c') {
        comparing = !comparing;
        reload();
        return;
    }
    if (value == 'r') {
        InterceptionCommand command{InterceptionAction::Reset};
        command.sequence = workspace.held->sequence;
        message = access.command(*session, command);
        reload();
        return;
    }
    input_overflow = false;
    input_sequence = workspace.held->sequence;
    input_revision = workspace.edit_revision;
    if (value == 'e') {
        editing = InterceptionAction::Edit;
        const auto& packet = workspace.edited ? *workspace.edited : workspace.held->packet;
        input = encode_packet_hex(packet.payload);
        message = "Edit payload hex. Enter saves locally; only explicit Forward sends changes.";
    } else {
        editing = InterceptionAction::EditField;
        input.clear();
        message = "Enter path=value (e.g. slotId=5). Enter saves locally; nothing is sent.";
    }
}

void TuiInterception::key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE) {
        cancel_input();
        message = "Cancelled. Interception unchanged.";
        return;
    }
    if (confirmation) {
        if (value == '\r' || value == '\n') {
            apply_confirmation();
        }
        return;
    }
    if (editing) {
        edit_key(value);
        return;
    }
    if (value == 'e' || value == 'E' || value == 'r' || value == 'c') {
        held_packet_key(value);
        return;
    }
    if (value == 'a') {
        reload();
        if (!workspace.ready || !session || !access.command) {
            message = "Interception requires an active encrypted Play session with a supported protocol.";
        } else if (workspace.held) {
            message = "Resolve the held packet before arming another rule.";
        } else {
            input_overflow = false;
            input = rule;
            editing = InterceptionAction::Arm;
            message = "Enter direction, packet ID, and optional timeout in milliseconds (" + to_string(MINIMUM_INTERCEPTION_TIMEOUT_MS) + ".." + to_string(MAXIMUM_INTERCEPTION_TIMEOUT_MS) + ").";
        }
    } else if (value == 'f') {
        confirm(InterceptionAction::Forward);
    } else if (value == 'd') {
        confirm(InterceptionAction::Drop);
    } else if (value == 'x') {
        confirm(InterceptionAction::Disable);
    } else if (value == 'j' || value == ']') {
        scroll(value == 'j' ? 1 : 5);
    } else if (value == 'k' || value == '[') {
        scroll(value == 'k' ? -1 : -5);
    }
}

string TuiInterception::state_label() const {
    if (!workspace.ready) {
        return "unavailable";
    }
    if (workspace.held) {
        return "HELD";
    }
    if (workspace.armed) {
        return "ARMED (one-shot)";
    }
    return "disabled";
}

string TuiInterception::input_label() const {
    if (*editing == InterceptionAction::Arm) {
        return "Rule: ";
    }
    if (*editing == InterceptionAction::Edit) {
        return "Hex: ";
    }
    return "Field: ";
}

string TuiInterception::confirmation_label() const {
    if (*confirmation == InterceptionAction::Drop) {
        return "DROP";
    }
    if (*confirmation == InterceptionAction::Disable) {
        return "DISABLE";
    }
    return workspace.edited ? "FORWARD EDITED" : "FORWARD ORIGINAL";
}

vector<string> TuiInterception::render(vector<string> screen, size_t columns) const {
    if (screen.size() < MINIMUM_TERMINAL_ROWS || columns < MINIMUM_TERMINAL_COLUMNS) {
        return screen;
    }
    for (auto& line : screen) {
        line.clear();
    }
    screen[0] = "Intercept | session " + (session ? to_string(*session) : "none");
    screen[1] = "State: " + state_label();
    if (workspace.held || workspace.armed) {
        screen[1] += " | " + selector(workspace.direction, workspace.identifier);
    }
    if (workspace.held) {
        screen[2] = "Held sequence " + to_string(workspace.held->sequence) + " | auto-forward in " + to_string(workspace.remaining_ms) + " ms";
        screen[3] = "Buffer: " + to_string(workspace.frames) + "/" + to_string(workspace.maximum_frames) + " frames | " + to_string(workspace.bytes) + "/" + to_string(workspace.maximum_bytes) + " bytes";
    } else {
        screen[2] = workspace.armed ? "Waiting for the next matching outgoing packet." : "a sets a rule. Opening from a selected packet prefills its type.";
    }
    screen[4] = workspace.edited ? "EDITED locally | f then Enter forwards edits; r resets." : "Outgoing held packet | e hex | E field | c compare";
    screen[5] = "Timeout/overflow/disable: discard edits and forward originals.";
    if (workspace.last_decision) {
        screen[6] = "Last decision: " + workspace.last_decision->action + " | sequence " + to_string(workspace.last_decision->held_sequence);
    }
    if (workspace.last_write && workspace.last_write->held_sequence) {
        screen[7] = "Last release of held #" + to_string(*workspace.last_write->held_sequence) + (workspace.last_write->written ? ": written to socket (not Minecraft acceptance)" : ": FAILED: " + workspace.last_write->error);
    }
    vector<string> lines;
    istringstream content(description);
    string line;
    const auto width = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    while (std::getline(content, line)) {
        if (line.empty()) {
            lines.emplace_back();
        }
        for (size_t start = 0; start < line.size(); start += width) {
            lines.push_back(line.substr(start, width));
        }
    }
    const auto count = screen.size() - 11;
    const auto offset = min(detail_offset, lines.size() > count ? lines.size() - count : 0);
    for (size_t index = 0; index < count && offset + index < lines.size(); ++index) {
        screen[8 + index] = lines[offset + index];
    }
    screen[screen.size() - 3] = message;
    screen[screen.size() - 2] = "e hex | E field | u bytes | [ ] details | Tab session";
    if (editing) {
        const string label = input_label();
        const auto available = columns - label.size() - 2;
        screen[screen.size() - 2] = label + input.substr(input.size() > available ? input.size() - available : 0) + "_";
    } else if (confirmation) {
        const string action = confirmation_label();
        screen[screen.size() - 2] = "Enter: " + action + " | session " + to_string(*session) + " sequence " + to_string(confirmed_sequence) + " | Esc cancel";
    }
    screen.back() = "a rule | f forward | d drop | x disable | c compare | r reset | Esc packets";
    if (editing) {
        screen.back() = *editing == InterceptionAction::Arm ? "Enter arm | Ctrl+U clear | Esc cancel" : "Enter save locally | Ctrl+U clear | Esc cancel";
    } else if (confirmation) {
        screen.back() = "Enter confirm | Esc cancel | Minecraft acceptance is not confirmed";
    }
    return screen;
}

}
