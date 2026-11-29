// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiInterception.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;

namespace {

string policy_label(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? "Hold selected packet only" : "Preserve packet order";
}

string policy_consequence(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? "Later packets continue; held packet may arrive out of order." : "Later packets in the same direction wait.";
}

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
    TuiTone state_tone = workspace.ready ? TuiTone::Value : TuiTone::Muted;

    if (workspace.held || workspace.armed) {
        state_tone = TuiTone::Modified;
    }

    page.status_tones.push_back(state_tone);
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
        if (comparing) {
            page.primary.title = "Original vs edited";
        } else {
            page.primary.title = payload_modified() ? "Modified locally" : "Held original packet";
        }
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
            result += ": written to socket";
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
        {"x Disable", 'x', workspace.ready && (workspace.armed || held) && !input_active()}
    };

    if (!workspace.held) {
        page.actions = {
            {"R Configure rule", 'R', configure},
            {"a Advanced rule", 'a', configure},
            {"x Disable", 'x', workspace.ready && workspace.armed}
        };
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
            const auto tone = modified ? TuiTone::Modified : writable ? TuiTone::Field : TuiTone::Muted;
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), tone}});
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

            page.secondary.lines.push_back(packet_field_value_type(*field.encoding) == "boolean" ? "Values: true or false" : "Strings need no quotes.");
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
        page.primary.lines = {
            string("Direction   ") + (rule_direction == PacketDirection::ClientToServer ? "c2s | to server" : "s2c | to client"),
            "Packet ID   " + (rule_identifier.empty() ? string("not selected") : rule_identifier),
            "Timeout     " + (rule_hold_mode == InterceptionHoldMode::UntilReleased ? string("not used until timed hold") : rule_timeout + " ms"),
            string("Hold mode   ") + (rule_hold_mode == InterceptionHoldMode::UntilReleased ? "Hold until released" : "Timed hold"),
            "Policy      " + policy_label(rule_policy)
        };
        page.primary.styles = {
            {{12, page.primary.lines[0].size() - 12, TuiTone::Field}},
            {{12, page.primary.lines[1].size() - 12, TuiTone::Type}},
            {{12, page.primary.lines[2].size() - 12, TuiTone::Modified}},
            {{12, page.primary.lines[3].size() - 12, TuiTone::Field}},
            {{12, page.primary.lines[4].size() - 12, TuiTone::Field}}
        };
        page.primary.selected = selected_rule_row;
        page.primary.wrap = false;
        page.primary.compact = true;
        page.shortcuts = {"Arrows select | Enter edits | Esc cancels setup"};
        page.actions = {
            {"d Direction", 'd'},
            {"I Packet ID", 'I'},
            {"T Timeout", 'T'},
            {"H Hold mode", 'H'},
            {"P Policy", 'P'},
            {"a Arm once", 'a', configure && !rule_identifier.empty(), false, true},
            {"Esc Cancel", TERMINAL_KEY_ESCAPE}
        };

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
        page.actions = {
            {*editing == InterceptionAction::Arm ? "Enter Arm once" : "Enter Apply", '\r', true, false, *editing == InterceptionAction::Arm},
            {"Esc Cancel", TERMINAL_KEY_ESCAPE}
        };
    } else if (confirmation) {
        page.prompt = "Enter: " + confirmation_label() + " | reviewed packet sequence " + to_string(confirmed_sequence);
        page.shortcuts = {"Enter confirm | Esc cancel"};
        page.actions = {
            {"Enter Confirm", '\r', true, false, *confirmation == InterceptionAction::Drop},
            {"Esc Cancel", TERMINAL_KEY_ESCAPE}
        };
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

        if (!page.primary.selected && !page.primary.lines.empty() && browser_protocol) {
            page.primary.lines.front() = "No matching catalog types. C clears filters; a enters a manual rule.";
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
            page.actions = {
                {"Enter Review rule", '\r', configure && target.has_value(), false, false, true},
                {"/ Search", '/'},
                {"d Direction", 'd'},
                {"C Clear", 'C'},
                {"H Hold mode", 'H', configure},
                {"P Policy", 'P', configure},
                {"R Settings", 'R', configure},
                {"a Manual rule", 'a', configure},
                {"x Disable", 'x', workspace.ready && workspace.armed}
            };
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

}
