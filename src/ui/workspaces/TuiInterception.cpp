// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiInterception.hpp"

#include "control/PacketHex.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "ui/components/TuiFieldInput.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketInjection.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::hex;
using std::int32_t;
using std::move;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;

namespace {

constexpr int MAXIMUM_INTERCEPTION_DETAIL_LINES = 8192;
constexpr size_t MAXIMUM_HEX_EDIT_CHARACTERS = 256 * 1024;
constexpr size_t MAXIMUM_FIELD_EDIT_CHARACTERS = 8192;

string selector(PacketDirection direction, int32_t identifier) {
    ostringstream output;
    output << (direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << hex << identifier;
    return output.str();
}

string timeout_argument(const InterceptionCommand& command) {
    return command.hold_mode == InterceptionHoldMode::UntilReleased ? "unlimited" : to_string(command.timeout_ms);
}

string policy_argument(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? " selected" : " ordered";
}

string policy_label(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? "Hold selected packet only" : "Preserve packet order";
}

string policy_consequence(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? "Later packets continue; held packet may arrive out of order." : "Later packets in the same direction wait.";
}

}

TuiInterception::TuiInterception(InterceptionWorkspaceAccess access) : access(move(access)) {
}

void TuiInterception::refresh(optional<uint64_t> next_session) {
    if (session != next_session) {
        cancel_input();
        session = next_session;
        rule = "c2s ";
        detail_offset = 0;
        described_sequence = 0;
        fields = {};
        original_fields = {};
        selected_field = 0;
        comparing = false;
        description = {};
        message.clear();
    }
    reload();
}

void TuiInterception::refresh_browser(const std::vector<SessionSnapshot>& sessions, optional<uint64_t> selected_session) {
    optional<int32_t> protocol;
    optional<SessionSnapshot> connection;
    for (const auto& current : sessions) {
        if (current.number == selected_session) {
            protocol = current.protocol;
            connection = current;
        }
    }
    const bool replaced = browser_connection && connection &&
        (browser_connection->identity != connection->identity || browser_connection->protocol_generation != connection->protocol_generation);
    const bool changed = session != selected_session || browser_protocol != protocol || replaced;
    browser_connection = move(connection);
    refresh(selected_session);
    catalog.refresh(sessions, selected_session);
    if (changed) {
        cancel_input();
        browser_protocol = protocol;
        catalog.set_search("");
        catalog.set_phase(ProtocolState::Play);
        rule = "c2s ";
        prepare_target();
    }
}

void TuiInterception::prepare_target() {
    const auto entry = catalog.selected_packet();
    if (browser_protocol && entry) {
        const auto previous = parse_interception_rule(rule);
        rule = selector(entry->context.direction, entry->identifier) + " " +
            (previous ? timeout_argument(*previous) : "unlimited") + policy_argument(previous ? previous->policy : InterceptionPolicy::SelectedOnly);
    }
}

void TuiInterception::navigate(int offset) {
    if (workspace.held && !comparing && !fields.fields.empty() && !input_active()) {
        selected_field = static_cast<size_t>(clamp(static_cast<long long>(selected_field) + offset, 0LL, static_cast<long long>(fields.fields.size() - 1)));
        detail_offset = 0;
        return;
    }
    if (workspace.held || input_active()) {
        scroll(offset);
        return;
    }
    catalog.navigate(offset);
    prepare_target();
}

void TuiInterception::reload() {
    workspace = session && access.snapshot ? access.snapshot(*session) : InterceptionSnapshot{};
    if (searching && workspace.held) {
        cancel_input();
    }
    const auto sequence = workspace.held ? workspace.held->sequence : 0;
    if (sequence != 0 && sequence != described_sequence && !input_active()) {
        message.clear();
    }
    const bool rule_changed = confirmed_rule && (workspace.direction != confirmed_rule->direction || workspace.identifier != confirmed_rule->identifier ||
        workspace.policy != confirmed_rule->policy || workspace.hold_mode != confirmed_rule->hold_mode);
    if (confirmation &&
        (!workspace.ready || confirmed_sequence != sequence || confirmed_revision != workspace.edit_revision || (sequence == 0 && (!workspace.armed || rule_changed)))) {
        confirmation.reset();
        message = "Interception changed; pending action cancelled. Review the current state.";
    }
    if (editing == InterceptionAction::Arm && (!workspace.ready || workspace.held)) {
        cancel_input();
        message = "Interception changed; rule setup cancelled.";
    }
    if (editing && *editing != InterceptionAction::Arm && (!workspace.ready || input_sequence != sequence || input_revision != workspace.edit_revision)) {
        cancel_input();
        message = "Held packet changed or expired; edit cancelled. Edits were not sent.";
    }
    if (sequence != described_sequence || described_revision != workspace.edit_revision || described_comparing != comparing) {
        const string selected_path = selected_field < fields.fields.size() ? fields.fields[selected_field].path : string{};
        const bool new_packet = described_sequence != sequence;
        fields = {};
        original_fields = {};
        if (new_packet) {
            selected_field = 0;
        }
        described_sequence = sequence;
        detail_offset = 0;
        described_revision = workspace.edit_revision;
        described_comparing = comparing;
        description = {};
        if (workspace.held) {
            const auto& original = workspace.held->packet;
            const auto& current = workspace.edited ? *workspace.edited : original;
            const auto& context = workspace.held->context;
            fields = make_packet_field_map(current, context);
            original_fields = make_packet_field_map(original, context);
            if (!new_packet) {
                for (size_t index = 0; index < fields.fields.size(); ++index) {
                    if (fields.fields[index].path == selected_path) {
                        selected_field = index;
                        break;
                    }
                }
            }
            if (!fields.fields.empty()) {
                selected_field = std::min(selected_field, fields.fields.size() - 1);
            }
            description = comparing ? tui_packet_comparison(original, current, context) : tui_packet_details(current, context);
        }
    }
}

void TuiInterception::open(const PacketHistoryEntry* selected) {
    visible = true;
    cancel_input();
    if (selected) {
        rule = selector(selected->context.direction, selected->packet.identifier) + " unlimited selected";
        catalog.clear_filters();
        catalog.set_phase(ProtocolState::Play);
        catalog.select_packet(selected->context.direction, selected->packet.identifier);
    } else if (workspace.armed || workspace.held) {
        rule = selector(workspace.direction, workspace.identifier) + " unlimited selected";
    }
    message.clear();
}

string TuiInterception::summary() const {
    if (workspace.held) {
        return "HELD #" + to_string(workspace.held->sequence) + " | " + (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? string("Hold until released") : to_string(workspace.remaining_ms) + " ms");
    }
    if (workspace.armed) {
        return "ARMED " + selector(workspace.direction, workspace.identifier);
    }
    return {};
}

bool TuiInterception::input_active() const {
    return searching || editing.has_value() || confirmation.has_value();
}

void TuiInterception::cancel_input() {
    searching = false;
    typed_field.reset();
    editing.reset();
    confirmation.reset();
    confirmed_rule.reset();
    input.clear();
    input_overflow = false;
    text_input.reset();
    rule_form = false;
    rule_field = RuleField::None;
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
    if (searching) {
        text_input.append(input, value, 64, TuiTextLines::Whitespace);
        return;
    }
    if (!editing || (rule_form && rule_field == RuleField::None)) {
        return;
    }
    text_input.append(input, value, limit, TuiTextLines::Whitespace);
    if (text_input.failed()) {
        input_overflow = true;
        message = text_input.error();
    }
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
    confirmed_rule = InterceptionCommand{action};
    confirmed_rule->direction = workspace.direction;
    confirmed_rule->identifier = workspace.identifier;
    confirmed_rule->policy = workspace.policy;
    confirmed_rule->hold_mode = workspace.hold_mode;
    confirmation = action;
}

void TuiInterception::apply_confirmation() {
    reload();
    if (!confirmation || !session || !access.command) {
        return;
    }
    InterceptionCommand command{*confirmation};
    command.sequence = confirmed_sequence;
    if (confirmed_sequence != 0) {
        command.expected_revision = confirmed_revision;
    }
    confirmation.reset();
    const auto result = access.command(*session, command);
    reload();
    message = result;
    if (workspace.last_decision && workspace.last_decision->held_sequence == command.sequence) {
        const auto& action = workspace.last_decision->action;
        if ((command.action == InterceptionAction::Forward && (action == "forward" || action == "forward_edited")) ||
            (command.action == InterceptionAction::Drop && action == "drop") ||
            (command.action == InterceptionAction::Disable && action == "disabled_forward")) {
            message.clear();
        }
    } else if (command.action == InterceptionAction::Disable && command.sequence == 0 && workspace.ready && !workspace.armed && !workspace.held) {
        message.clear();
    }
}

bool TuiInterception::open_bytes(TuiByteInspector& inspector) {
    reload();
    return session && workspace.ready && inspector.open_held(*session, workspace, access);
}

void TuiInterception::apply_edit() {
    reload();
    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }
    if (!editing || !session || !access.command || input_overflow) {
        return;
    }
    InterceptionCommand command{*editing};
    command.sequence = input_sequence;
    if (*editing != InterceptionAction::Arm) {
        command.expected_revision = input_revision;
    }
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
        command.expression = typed_field ? tui_field_expression(*typed_field, input) : input;
    }
    const bool was_armed = workspace.armed;
    editing.reset();
    rule_form = false;
    rule_field = RuleField::None;
    const auto result = access.command(*session, command);
    reload();
    message = result;
    const bool unchanged = workspace.held && workspace.held->sequence == input_sequence && workspace.edit_revision == input_revision;
    if (command.action != InterceptionAction::Arm && unchanged) {
        editing = command.action;
    } else if (command.action != InterceptionAction::Arm && workspace.held && workspace.held->sequence == input_sequence) {
        typed_field.reset();
        message.clear();
    } else if (command.action == InterceptionAction::Arm && !was_armed && workspace.armed &&
        workspace.direction == command.direction && workspace.identifier == command.identifier) {
        message.clear();
    }
}

void TuiInterception::edit_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        apply_edit();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        input_overflow = false;
        text_input.reset();
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(input);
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
        command.expected_revision = workspace.edit_revision;
        const auto result = access.command(*session, command);
        reload();
        message = result;
        return;
    }
    typed_field.reset();
    input_overflow = false;
    text_input.reset();
    input_sequence = workspace.held->sequence;
    input_revision = workspace.edit_revision;
    if (value == 'e') {
        editing = InterceptionAction::Edit;
        const auto& packet = workspace.edited ? *workspace.edited : workspace.held->packet;
        input = encode_packet_hex(packet.payload);
        message.clear();
    } else {
        editing = InterceptionAction::EditField;
        input.clear();
        message.clear();
    }
}

void TuiInterception::edit_selected_field() {
    reload();
    if (!workspace.ready || !workspace.held || fields.status != StructuredDecodeStatus::Complete || selected_field >= fields.fields.size()) {
        message = "This packet has no complete editable field layout. Use raw hex editing.";
        return;
    }
    const auto& field = fields.fields[selected_field];
    const auto value = tui_field_input(workspace.edited ? *workspace.edited : workspace.held->packet, workspace.held->context, field);
    if (!value) {
        message = value.error();
        return;
    }
    typed_field = field;
    input = *value;
    input_sequence = workspace.held->sequence;
    input_revision = workspace.edit_revision;
    input_overflow = false;
    text_input.reset();
    editing = InterceptionAction::EditField;
    message.clear();
}

string TuiInterception::configured_rule() const {
    return string(rule_direction == PacketDirection::ClientToServer ? "c2s " : "s2c ") + rule_identifier + " " + (rule_hold_mode == InterceptionHoldMode::UntilReleased ? "unlimited" : rule_timeout) + policy_argument(rule_policy);
}

void TuiInterception::configure_rule() {
    reload();
    if (!session || !workspace.ready || workspace.held || !access.command) {
        message = workspace.held ? "Resolve the held packet first." : "Interception is unavailable for this session.";
        return;
    }
    const auto parsed = parse_interception_rule(rule);
    rule_direction = parsed ? parsed->direction : PacketDirection::ClientToServer;
    rule_identifier = parsed ? selector(parsed->direction, parsed->identifier).substr(4) : "";
    rule_timeout = to_string(parsed ? parsed->timeout_ms : DEFAULT_INTERCEPTION_TIMEOUT_MS);
    rule_hold_mode = parsed ? parsed->hold_mode : InterceptionHoldMode::UntilReleased;
    rule_policy = parsed ? parsed->policy : InterceptionPolicy::SelectedOnly;
    rule_form = true;
    rule_field = RuleField::None;
    selected_rule_row = rule_identifier.empty() ? 1 : 0;
    editing = InterceptionAction::Arm;
    input.clear();
    input_overflow = false;
    text_input.reset();
    message.clear();
}

bool TuiInterception::select_rule_row(size_t row) {
    if (!rule_form || rule_field != RuleField::None || row > 4) {
        return false;
    }
    selected_rule_row = row;
    rule_key('\r');
    return true;
}

void TuiInterception::escape(std::string_view sequence) {
    if (!rule_form || rule_field != RuleField::None) {
        return;
    }
    if (sequence == "\x1b[Z") {
        selected_rule_row = (selected_rule_row + 4) % 5;
    } else if (const auto step = terminal_vertical_step(sequence)) {
        selected_rule_row = static_cast<size_t>(clamp(static_cast<int>(selected_rule_row) + *step, 0, 4));
    }
}

void TuiInterception::rule_key(unsigned char value) {
    reload();
    if (!rule_form) {
        return;
    }
    if (rule_field != RuleField::None) {
        if (value == '\r' || value == '\n') {
            if (!text_input.ready() || input_overflow) {
                message = text_input.error();
                return;
            }
            const auto first = input.find_first_not_of(" \t\r\n");
            if (first == string::npos) {
                message = rule_field == RuleField::Identifier ? "Packet ID is missing." : "Timeout is missing.";
                return;
            }
            const auto value = input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1);
            if (rule_field == RuleField::Identifier) {
                const auto checked = parse_packet_selector(rule_direction == PacketDirection::ClientToServer ? "c2s" : "s2c", value);
                if (!checked) {
                    message = checked.error();
                    return;
                }
                rule_identifier = selector(checked->direction, checked->identifier).substr(4);
            } else {
                const auto checked = parse_interception_rule("c2s 0 " + value);
                if (!checked) {
                    message = checked.error();
                    return;
                }
                rule_timeout = to_string(checked->timeout_ms);
                rule_hold_mode = checked->hold_mode;
            }
            rule_field = RuleField::None;
            input.clear();
            message.clear();
        } else {
            if (value == TERMINAL_KEY_CLEAR) {
                input.clear();
                input_overflow = false;
                text_input.reset();
                message.clear();
            } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
                text_input.backspace(input);
            } else {
                paste_character(value);
            }
        }
        return;
    }
    if (value == '\t') {
        selected_rule_row = (selected_rule_row + 1) % 5;
    } else if (value == 'j' || value == 'k') {
        selected_rule_row = static_cast<size_t>(clamp(static_cast<int>(selected_rule_row) + (value == 'k' ? -1 : 1), 0, 4));
    } else if (value == 'd' || ((value == '\r' || value == '\n') && selected_rule_row == 0)) {
        rule_direction = rule_direction == PacketDirection::ClientToServer ? PacketDirection::ServerToClient : PacketDirection::ClientToServer;
    } else if (value == 'P' || ((value == '\r' || value == '\n') && selected_rule_row == 4)) {
        rule_policy = rule_policy == InterceptionPolicy::SelectedOnly ? InterceptionPolicy::PreserveOrder : InterceptionPolicy::SelectedOnly;
    } else if (value == 'H' || ((value == '\r' || value == '\n') && selected_rule_row == 3)) {
        rule_hold_mode = rule_hold_mode == InterceptionHoldMode::Timed ? InterceptionHoldMode::UntilReleased : InterceptionHoldMode::Timed;
    } else if (value == 'I' || value == 'T' || value == '\r' || value == '\n') {
        if (value == 'I') {
            selected_rule_row = 1;
        } else if (value == 'T') {
            selected_rule_row = 2;
        }
        rule_field = selected_rule_row == 1 ? RuleField::Identifier : RuleField::Timeout;
        input = rule_field == RuleField::Identifier ? rule_identifier : rule_timeout;
        input_overflow = false;
        text_input.reset();
    } else if (value == 'a') {
        if (rule_identifier.empty()) {
            message = "Choose a packet ID before arming.";
            selected_rule_row = 1;
            return;
        }
        input = configured_rule();
        apply_edit();
    }
}

void TuiInterception::key(unsigned char value) {
    if (value == TERMINAL_KEY_ESCAPE) {
        if (rule_form && rule_field != RuleField::None) {
            rule_field = RuleField::None;
            input.clear();
            input_overflow = false;
            text_input.reset();
            message.clear();
            return;
        }
        cancel_input();
        message = "Cancelled. Interception unchanged.";
        return;
    }
    if (searching) {
        if (value == '\r' || value == '\n') {
            if (catalog.set_search(input)) {
                searching = false;
                prepare_target();
            } else {
                message = catalog.message;
            }
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            text_input.reset();
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            text_input.backspace(input);
        } else {
            paste_character(value);
        }
        return;
    }
    if (!workspace.held && !input_active()) {
        if (value == 'P') {
            const auto target = parse_interception_rule(rule);
            if (target) {
                const auto policy = target->policy == InterceptionPolicy::SelectedOnly ? InterceptionPolicy::PreserveOrder : InterceptionPolicy::SelectedOnly;
                rule = selector(target->direction, target->identifier) + " " + timeout_argument(*target) + policy_argument(policy);
            }
            return;
        }
        if (value == 'H') {
            const auto target = parse_interception_rule(rule);
            if (target) {
                rule = selector(target->direction, target->identifier) + " " +
                    (target->hold_mode == InterceptionHoldMode::Timed ? string("unlimited") : to_string(DEFAULT_INTERCEPTION_TIMEOUT_MS)) + policy_argument(target->policy);
            }
            return;
        }
        if (value == '/') {
            searching = true;
            input = catalog.search_text();
            text_input.reset();
            return;
        }
        if (value == 'd' || value == 'C') {
            if (value == 'd') {
                catalog.cycle_direction();
            } else {
                catalog.clear_filters();
                catalog.set_phase(ProtocolState::Play);
            }
            prepare_target();
            return;
        }
        if (value == 'j' || value == 'k') {
            navigate(value == 'j' ? 1 : -1);
            return;
        }
        if (value == '\r' || value == '\n') {
            key('a');
            return;
        }
    }
    if (rule_form) {
        rule_key(value);
        return;
    }
    if (value == 'R' && !editing && !confirmation) {
        configure_rule();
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
    if (workspace.held && !comparing && (value == '\r' || value == '\n')) {
        edit_selected_field();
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
            text_input.reset();
            input = rule;
            editing = InterceptionAction::Arm;
            message.clear();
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
    return parse_interception_rule(rule) ? "PREPARED (not armed)" : "disabled";
}

string TuiInterception::input_label() const {
    if (*editing == InterceptionAction::Arm) {
        return "Rule: ";
    }
    if (*editing == InterceptionAction::Edit) {
        return "Hex: ";
    }
    return typed_field ? "Set " + typed_field->path + " = " : "Field: ";
}

bool TuiInterception::payload_modified() const {
    return workspace.held && workspace.edited && workspace.edited->payload != workspace.held->packet.payload;
}

string TuiInterception::confirmation_label() const {
    if (*confirmation == InterceptionAction::Drop) {
        return "DROP HELD PACKET";
    }
    if (*confirmation == InterceptionAction::Disable) {
        return workspace.held ? "DISABLE | FORWARD ORIGINAL" : "DISABLE RULE";
    }
    return payload_modified() ? "FORWARD EDITED" : "FORWARD ORIGINAL";
}

void TuiInterception::scroll_to(size_t offset) {
    detail_offset = offset;
}

TuiPage TuiInterception::render(size_t rows, size_t columns) const {
    TuiPage page;
    page.investigation = true;
    page.action_toolbar = true;
    page.title = session ? "Intercept | current connection" : "Intercept | waiting for a connection";
    string state = "State: " + state_label();
    if (workspace.held || workspace.armed) {
        state += " | " + policy_label(workspace.policy);
    }
    if (workspace.held) {
        state += " | " + selector(workspace.held->context.direction, workspace.held->packet.identifier) + " | " +
            packet_name(workspace.held->packet, workspace.held->context);
    } else if (workspace.armed) {
        state += " | " + selector(workspace.direction, workspace.identifier) +
            (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? " | Hold until released" : " | Timed hold");
    }

    page.status.push_back(state);
    page.status_tones.push_back(workspace.held || workspace.armed ? TuiTone::Modified : workspace.ready ? TuiTone::Value : TuiTone::Muted);
    const bool held = workspace.ready && workspace.held.has_value() && (workspace.hold_mode == InterceptionHoldMode::UntilReleased || workspace.remaining_ms > 0);
    if (workspace.held) {
        page.status.push_back("Held sequence " + to_string(workspace.held->sequence) + " | " + (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? string("Hold until released") : "auto-forward in " + to_string(workspace.remaining_ms) + " ms"));
        page.status_tones.push_back(TuiTone::Modified);
        if (workspace.policy == InterceptionPolicy::PreserveOrder) {
            page.status.push_back("Buffer: " + to_string(workspace.frames) + "/" + to_string(workspace.maximum_frames) + " frames | " +
                to_string(workspace.bytes) + "/" + to_string(workspace.maximum_bytes) + " bytes");
            page.status_tones.push_back(TuiTone::Muted);
        }
        page.primary = description;
        page.primary.title = comparing ? "Original vs edited" : payload_modified() ? "Modified locally" : "Held original packet";
    } else {
        page.primary.title = workspace.armed ? "Waiting for matching traffic" : "One-shot interception";
        page.primary.compact = true;
        if (!session) {
            page.primary.lines = {"No active connection selected."};
        } else if (!workspace.ready) {
            page.primary.lines = {"Interception is unavailable for this session.", "Inspected Play traffic is required."};
        } else {
            page.primary.lines = {workspace.armed ? "Rule armed; no matching packet held yet." : "No packet is held."};
        }
    }
    if (workspace.last_decision) {
        page.primary.lines.push_back("Last decision: " + workspace.last_decision->action + " | sequence " + to_string(workspace.last_decision->held_sequence));
    }
    if (workspace.last_write && workspace.last_write->held_sequence) {
        string result = "Last release of held #" + to_string(*workspace.last_write->held_sequence);
        if (workspace.last_write->written) {
            result += ": written to socket (not Minecraft acceptance)";
        } else {
            result += ": FAILED: " + workspace.last_write->error;
        }
        page.status.push_back(result);
        page.status_tones.push_back(workspace.last_write->written ? TuiTone::Value : TuiTone::Error);
    }
    page.primary.offset = detail_offset;
    page.primary.focused = true;
    page.message = message;
    if (!input_active()) {
        const auto sentence = page.message.find(". ");
        if (sentence != string::npos) {
            page.message.resize(sentence + 1);
        }
    }
    page.message_tone = editing && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    if (workspace.held || workspace.armed) {
        page.shortcuts = {"Shift+Tab actions | " + policy_consequence(workspace.policy)};
    }
    const bool configure = session && workspace.ready && !workspace.held;
    const bool available = held && !input_active();
    page.actions = {
        {payload_modified() ? "f Forward edited" : "f Forward unchanged", 'f', available, false, false, true},
        {"d Drop", 'd', available, false, true},
        {"e Edit hex", 'e', available},
        {comparing ? "c Show edited" : "c Compare", 'c', available, comparing},
        {"r Reset", 'r', available && workspace.edited.has_value()},
        {"u Bytes", 'u', available},
        {"E Expression", 'E', available},
        {"x Disable", 'x', workspace.ready && (workspace.armed || held) && !input_active()}};
    if (!workspace.held) {
        page.actions = {{"R Configure rule", 'R', configure}, {"a Advanced rule", 'a', configure}, {"x Disable", 'x', workspace.ready && workspace.armed}};
    }
    if (workspace.held && !comparing && !fields.fields.empty()) {
        page.primary = {};
        page.primary.list_key = "held-fields";
        page.primary.list_generation = workspace.held->sequence;
        page.primary.title = payload_modified() ? "Packet fields | Modified locally" : "Held original packet | fields";
        page.primary.wrap = false;
        page.primary.selectable = true;
        page.primary.selected = selected_field;
        page.primary.focused = true;
        for (const auto& field : fields.fields) {
            const bool writable = fields.status == StructuredDecodeStatus::Complete && field.encoding && !packet_field_value_type(*field.encoding).empty();
            bool modified = false;
            for (const auto& original : original_fields.fields) {
                if (original.path == field.path) {
                    modified = original.value != field.value;
                    break;
                }
            }
            page.primary.lines.push_back(field.path + " = " + terminal_text(field.value, 1024) + (modified ? " [modified]" : "") + (writable ? "" : " [read-only]"));
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), modified ? TuiTone::Modified : writable ? TuiTone::Field : TuiTone::Muted}});
        }
        const auto& field = fields.fields[selected_field];
        page.secondary.title = "Selected field";
        page.secondary.lines = {"Field: " + field.path, "Type: " + field.type};
        for (const auto& original : original_fields.fields) {
            if (original.path == field.path) {
                page.secondary.lines.push_back("Original: " + original.value);
                break;
            }
        }
        page.secondary.lines.push_back("Current: " + field.value);
        const bool writable = fields.status == StructuredDecodeStatus::Complete && field.encoding && !packet_field_value_type(*field.encoding).empty();
        if (writable) {
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " (" + number + ")");
            }
            page.secondary.lines.push_back(packet_field_value_type(*field.encoding) == "boolean" ? "Values: true or false" : "Enter edits locally; strings need no quotes.");
        } else {
            page.secondary.lines.push_back("Structural or unsupported encoding; use raw hex editing.");
        }
        page.secondary.offset = detail_offset;
        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.primary_rows = std::min(size_t{4}, std::max(size_t{1}, tui_panel_rows(page, rows) / 3));
        page.resizable = true;
        page.shortcuts = {"Shift+Tab actions | " + policy_consequence(workspace.policy)};
        page.actions.insert(page.actions.begin(), {"Enter Edit value", '\r', held && writable && !input_active()});
    }
    if (rule_form) {
        page.primary.title = "Rule settings | local";
        page.primary.lines = {string("Direction   ") + (rule_direction == PacketDirection::ClientToServer ? "c2s | to server" : "s2c | to client"),
            "Packet ID   " + (rule_identifier.empty() ? string("not selected") : rule_identifier), "Timeout     " + (rule_hold_mode == InterceptionHoldMode::UntilReleased ? string("not used until timed hold") : rule_timeout + " ms"),
            string("Hold mode   ") + (rule_hold_mode == InterceptionHoldMode::UntilReleased ? "Hold until released" : "Timed hold"),
            "Policy      " + policy_label(rule_policy)};
        page.primary.styles = {{{12, page.primary.lines[0].size() - 12, TuiTone::Field}},
            {{12, page.primary.lines[1].size() - 12, TuiTone::Type}}, {{12, page.primary.lines[2].size() - 12, TuiTone::Modified}}, {{12, page.primary.lines[3].size() - 12, TuiTone::Field}}, {{12, page.primary.lines[4].size() - 12, TuiTone::Field}}};
        page.primary.selected = selected_rule_row;
        page.primary.wrap = false;
        page.primary.compact = true;
        page.shortcuts = {"Arrows select | Enter edits | Esc cancels setup"};
        page.actions = {{"d Direction", 'd'}, {"I Packet ID", 'I'}, {"T Timeout", 'T'}, {"H Hold mode", 'H'}, {"P Policy", 'P'}, {"a Arm once", 'a', configure && !rule_identifier.empty(), false, true},
            {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        if (rule_field != RuleField::None) {
            const string label = rule_field == RuleField::Identifier ? "Packet ID: " : "Timeout ms or unlimited: ";
            const size_t available = columns > label.size() + 1 ? columns - label.size() - 1 : 0;
            page.prompt = label + tui_text_tail(input, available) + '_';
            page.shortcuts = {"Enter saves setting | Ctrl+U clear | Esc back"};
            page.actions = {{"Enter Save setting", '\r'}, {"Esc Back", TERMINAL_KEY_ESCAPE}};
        }
    } else if (editing) {
        const string label = input_label();
        const size_t available = columns > label.size() + 1 ? columns - label.size() - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.shortcuts = {*editing == InterceptionAction::Arm ? "Enter arms once | Ctrl+U clear | Esc cancel" : "Enter saves locally | Ctrl+U clear | Esc cancel"};
        page.actions = {{*editing == InterceptionAction::Arm ? "Enter Arm once" : "Enter Apply", '\r', true, false, *editing == InterceptionAction::Arm}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (confirmation) {
        page.prompt = "Enter: " + confirmation_label() + " | reviewed packet sequence " + to_string(confirmed_sequence);
        page.shortcuts = {"Enter confirm | Esc cancel | Minecraft acceptance is not confirmed"};
        page.actions = {{"Enter Confirm", '\r', true, false, *confirmation == InterceptionAction::Drop}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    if (!workspace.held && !rule_form) {
        const auto browser = catalog.render(columns, rows, {});
        page.secondary = page.primary;
        if (workspace.ready) {
            page.secondary.lines.clear();
        }
        page.secondary.title = workspace.armed ? "Active interception | waiting" : "Interception target | local";
        const auto target = parse_interception_rule(rule);
        page.secondary.lines.push_back("Prepared target: " + (target ? selector(target->direction, target->identifier) : string("manual ID required")));
        if (target) {
            const MinecraftPacket packet{target->identifier, {}};
            const PacketContext context{browser_protocol.value_or(0), ProtocolState::Play, target->direction};
            page.secondary.lines.push_back(target->hold_mode == InterceptionHoldMode::UntilReleased ? "Hold until released" : "Timed hold | Timeout: " + to_string(target->timeout_ms) + " ms after a match");
            page.secondary.lines.push_back(policy_label(target->policy));
            page.secondary.lines.push_back(policy_consequence(target->policy));
            page.secondary.lines.insert(page.secondary.lines.begin() + 1, "Packet: " + packet_name(packet, context) + " | Play");
            page.secondary.lines.push_back(workspace.ready ? "Ready to review and arm" : "Unavailable: inspected Play connection required");
        }
        if (workspace.armed) {
            page.secondary.lines.insert(page.secondary.lines.begin(), "Armed target: " + selector(workspace.direction, workspace.identifier) +
                (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? " | Hold until released" : " | Timed hold"));
            page.secondary.lines.push_back("Browsing prepares another target; it does not change the armed rule.");
        }
        page.secondary.lines.push_back("One match only | Expiry/overflow forwards originals and discards edits.");
        page.secondary.offset = detail_offset;
        page.primary = browser.primary;
        if (!page.primary.selected && !page.primary.lines.empty()) {
            page.primary.lines.front() = browser_protocol ? "No matching catalog types. C clears filters; a enters a manual rule." : page.primary.lines.front();
        }
        if (!browser_protocol) {
            page.primary.lines = {"Select a connection with a known protocol to browse packet types."};
            page.primary.selected.reset();
            page.primary.selectable = false;
        }
        page.primary.focused = true;
        page.resizable = true;
        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.primary_rows = std::min(size_t{6}, std::max(size_t{1}, tui_panel_rows(page, rows) / 3));
        if (browser_protocol && browser.status.size() > 1) {
            page.status.push_back(browser.status.back());
            page.status_tones.push_back(TuiTone::Muted);
        }
        page.shortcuts = {"Shift+Tab actions | Arrows select target | Enter reviews rule | { } details"};
        if (!input_active()) {
            page.actions = {{"Enter Review rule", '\r', configure && target.has_value(), false, false, true}, {"/ Search", '/'}, {"d Direction", 'd'},
                {"C Clear", 'C'}, {"H Hold mode", 'H', configure}, {"P Policy", 'P', configure}, {"R Settings", 'R', configure}, {"a Manual rule", 'a', configure}, {"x Disable", 'x', workspace.ready && workspace.armed}};
        }
        if (searching) {
            page.prompt = "Search name or hex ID: " + tui_text_tail(input, columns > 25 ? columns - 25 : 0) + '_';
            page.shortcuts = {"Enter applies search | Esc cancels"};
            page.actions = {{"Enter Search", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        }
    }
    if (confirmation) {
        page.secondary.title = "Review decision";
        page.secondary.lines = {"Action: " + confirmation_label(), "Policy: " + policy_label(workspace.policy)};
        if (workspace.held) {
            page.secondary.lines.push_back(workspace.policy == InterceptionPolicy::PreserveOrder ?
                "Buffered following packets: release unchanged." : "Later packets already continue independently; no following queue to release.");
            if (*confirmation == InterceptionAction::Disable && workspace.edited) {
                page.secondary.lines.push_back("Local edits will be discarded; the held original will be forwarded.");
            }
        } else {
            page.secondary.lines.push_back("Stop waiting for a match. No packet is held.");
        }
        page.secondary.offset = 0;
        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.primary_rows = std::max(size_t{1}, tui_panel_rows(page, rows) / 3);
    }
    return page;
}

}
