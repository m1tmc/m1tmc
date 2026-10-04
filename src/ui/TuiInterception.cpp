#include "ui/TuiInterception.hpp"
#include "control/PacketInspection.hpp"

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
        description.clear();
        message.clear();
    }
    reload();
}

void TuiInterception::reload() {
    workspace = session && access.snapshot ? access.snapshot(*session) : InterceptionSnapshot{};
    const auto sequence = workspace.held ? workspace.held->sequence : 0;
    if (confirmation && (!workspace.ready || confirmed_sequence != sequence || (sequence == 0 && !workspace.armed))) {
        confirmation.reset();
        message = "Interception changed; pending action cancelled. Review the current state.";
    }
    if (sequence != described_sequence) {
        described_sequence = sequence;
        detail_offset = 0;
        description = workspace.held ? describe_packet(workspace.held->packet, workspace.held->context) : string{};
    }
}

void TuiInterception::open(const PacketHistoryEntry* selected) {
    visible = true;
    cancel_input();
    if (selected) rule = selector(selected->context.direction, selected->packet.identifier) + " 30000";
    else if (workspace.armed || workspace.held) rule = selector(workspace.direction, workspace.identifier) + " 30000";
    message = "a configures a one-shot rule. Opening this panel does not intercept traffic.";
}

string TuiInterception::summary() const {
    if (workspace.held) return "Interception HELD #" + to_string(workspace.held->sequence) + " | " + to_string(workspace.remaining_ms) + " ms | t intercept";
    return workspace.armed ? "Interception ARMED " + selector(workspace.direction, workspace.identifier) + " | t intercept" : string{};
}

bool TuiInterception::input_active() const { return editing || confirmation.has_value(); }
void TuiInterception::cancel_input() { editing = false; confirmation.reset(); input.clear(); }
void TuiInterception::close() { cancel_input(); visible = false; }
void TuiInterception::scroll(int offset) { detail_offset = static_cast<size_t>(clamp(static_cast<int>(detail_offset) + offset, 0, 8192)); }
optional<PacketHistoryEntry> TuiInterception::inspection_packet() const { return workspace.held; }

void TuiInterception::paste_character(unsigned char value) {
    if (editing && value >= 32 && value <= 126 && input.size() < 96) input.push_back(static_cast<char>(value));
}

void TuiInterception::confirm(ConsoleAction action) {
    reload();
    if (!workspace.ready || !session || !access.command) {
        message = "Interception requires an active encrypted protocol-772 Play session.";
        return;
    }
    if (action != ConsoleAction::InterceptOff && !workspace.held) {
        message = "No packet is held. Arm a rule and generate matching traffic first.";
        return;
    }
    if (action == ConsoleAction::InterceptOff && !workspace.armed && !workspace.held) {
        message = "Interception is already disabled.";
        return;
    }
    confirmed_sequence = workspace.held ? workspace.held->sequence : 0;
    confirmation = action;
}

void TuiInterception::key(unsigned char value) {
    if (value == 27) {
        cancel_input();
        message = "Cancelled. Interception unchanged.";
        return;
    }
    if (confirmation) {
        if (value != '\r' && value != '\n') return;
        reload();
        if (!confirmation || !session || !access.command) return;
        ConsoleCommand command{*confirmation};
        command.session = *session;
        command.sequence = confirmed_sequence;
        confirmation.reset();
        message = access.command(*session, command);
        reload();
        return;
    }
    if (editing) {
        if (value == '\r' || value == '\n') {
            if (!session || !access.command) return;
            const auto command = parse_console_command("intercept " + to_string(*session) + " " + input);
            if (!command) {
                message = command.error();
                return;
            }
            rule = input;
            editing = false;
            message = access.command(*session, *command);
            reload();
        } else if (value == 21) input.clear();
        else if (value == 127 || value == 8) {
            if (!input.empty()) input.pop_back();
        } else paste_character(value);
        return;
    }
    if (value == 'a') {
        reload();
        if (!workspace.ready || !session || !access.command) message = "Interception requires an active encrypted protocol-772 Play session.";
        else if (workspace.held) message = "Resolve the held packet before arming another rule.";
        else {
            input = rule;
            editing = true;
            message = "Enter direction, packet ID, and optional timeout in milliseconds (100..30000).";
        }
    } else if (value == 'f') confirm(ConsoleAction::InterceptForward);
    else if (value == 'd') confirm(ConsoleAction::InterceptDrop);
    else if (value == 'x') confirm(ConsoleAction::InterceptOff);
    else if (value == 'j' || value == ']') scroll(value == 'j' ? 1 : 5);
    else if (value == 'k' || value == '[') scroll(value == 'k' ? -1 : -5);
}

vector<string> TuiInterception::render(vector<string> screen, size_t columns) const {
    if (screen.size() < 24 || columns < 80) return screen;
    for (auto& line : screen) line.clear();
    screen[0] = "m1tmc | INTERCEPT | session " + (session ? to_string(*session) : "none");
    screen[1] = "State: " + string(!workspace.ready ? "unavailable" : workspace.held ? "HELD" : workspace.armed ? "ARMED (one-shot)" : "disabled");
    if (workspace.held || workspace.armed) screen[1] += " | " + selector(workspace.direction, workspace.identifier);
    if (workspace.held) {
        screen[2] = "Held sequence " + to_string(workspace.held->sequence) + " | auto-forward in " + to_string(workspace.remaining_ms) + " ms";
        screen[3] = "Buffer: " + to_string(workspace.frames) + "/" + to_string(workspace.maximum_frames) + " frames | " + to_string(workspace.bytes) + "/" + to_string(workspace.maximum_bytes) + " bytes";
    } else screen[2] = workspace.armed ? "Waiting for the next matching outgoing packet." : "Select a packet before opening this panel to prefill its direction and ID.";
    screen[4] = "Matches after automatic transforms. Followers wait in the same direction.";
    screen[5] = "Timeout/overflow forwards unchanged and disarms. Drop removes only the held head.";
    if (workspace.last_decision) screen[6] = "Last decision: " + workspace.last_decision->action + " | sequence " + to_string(workspace.last_decision->held_sequence);
    vector<string> lines;
    istringstream content(description);
    string line;
    const auto width = min(columns - 1, size_t{199});
    while (std::getline(content, line)) {
        if (line.empty()) lines.emplace_back();
        for (size_t start = 0; start < line.size(); start += width) lines.push_back(line.substr(start, width));
    }
    const auto count = screen.size() - 11;
    const auto offset = min(detail_offset, lines.size() > count ? lines.size() - count : 0);
    for (size_t index = 0; index < count && offset + index < lines.size(); ++index) screen[8 + index] = lines[offset + index];
    screen[screen.size() - 3] = message;
    if (editing) {
        const auto available = columns - 8;
        screen[screen.size() - 2] = "Rule: " + input.substr(input.size() > available ? input.size() - available : 0) + "_";
    }
    else if (confirmation) {
        const string action = *confirmation == ConsoleAction::InterceptDrop ? "DROP" : *confirmation == ConsoleAction::InterceptOff ? "DISABLE" : "FORWARD";
        screen[screen.size() - 2] = "Enter: " + action + " | session " + to_string(*session) + " sequence " + to_string(confirmed_sequence) + " | Esc cancel";
    }
    screen.back() = editing ? "Enter arm | Ctrl+U clear | Esc cancel" : "Esc packets | a rule | f forward | d drop | x off | u bytes | [ ] fields";
    return screen;
}

}
