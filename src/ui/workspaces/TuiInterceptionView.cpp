// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiInterception.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;

namespace {

string policy_label(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? community_messages().text("tui.interception.hold_selected_packet_only") : community_messages().text("tui.interception.preserve_packet_order");
}

string policy_consequence(InterceptionPolicy policy) {
    return policy == InterceptionPolicy::SelectedOnly ? community_messages().text("tui.interception.later_packets_continue_held_packet_may_arrive_out_of") : community_messages().text("tui.interception.later_packets_in_the_same_direction_wait");
}

}

TuiPage TuiInterception::render(size_t rows, size_t columns) const {
    TuiPage page;
    page.investigation = true;
    page.action_toolbar = true;
    page.title = session ? community_messages().text("tui.interception.intercept_current_connection") : community_messages().text("tui.interception.intercept_waiting_for_a_connection");
    string state = community_messages().text("tui.interception.state", {{"state_label", state_label()}});

    if (workspace.held || workspace.armed) {
        state += " | " + policy_label(workspace.policy);
    }

    if (workspace.held) {
        state += " | " + selector(workspace.held->context.direction, workspace.held->packet.identifier) + " | " +
            packet_name(workspace.held->packet, workspace.held->context);
    } else if (workspace.armed) {
        state += " | " + selector(workspace.direction, workspace.identifier) +
            (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.hold_until_released_2") : community_messages().text("tui.interception.timed_hold"));
    }

    page.status.push_back(state);
    TuiTone state_tone = workspace.ready ? TuiTone::Value : TuiTone::Muted;

    if (workspace.held || workspace.armed) {
        state_tone = TuiTone::Modified;
    }

    page.status_tones.push_back(state_tone);
    const bool held = workspace.ready && workspace.held.has_value() && (workspace.hold_mode == InterceptionHoldMode::UntilReleased || workspace.remaining_ms > 0);

    if (workspace.held) {
        page.status.push_back((workspace.hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.held_sequence_hold_until_released", {{"held_sequence", to_string(workspace.held->sequence)}}) : community_messages().text("tui.interception.held_sequence_auto_forward_in_ms", {{"held_sequence", to_string(workspace.held->sequence)}, {"workspace_remaining_ms", to_string(workspace.remaining_ms)}})));
        page.status_tones.push_back(TuiTone::Modified);

        if (workspace.policy == InterceptionPolicy::PreserveOrder) {
            page.status.push_back(community_messages().text("tui.interception.buffer_frames_bytes", {{"workspace_frames", to_string(workspace.frames)}, {"workspace_maximum_frames", to_string(workspace.maximum_frames)}, {"workspace_bytes", to_string(workspace.bytes)}, {"workspace_maximum_bytes", to_string(workspace.maximum_bytes)}}));
            page.status_tones.push_back(TuiTone::Muted);
        }

        page.primary = description;
        if (comparing) {
            page.primary.title = community_messages().text("tui.packetpresentation.original_vs_edited");
        } else {
            page.primary.title = payload_modified() ? community_messages().text("tui.interception.modified_locally") : community_messages().text("tui.interception.held_original_packet");
        }
    } else {
        page.primary.title = workspace.armed ? community_messages().text("tui.interception.waiting_for_matching_traffic") : community_messages().text("tui.help.one_shot_interception");
        page.primary.compact = true;

        if (!session) {
            page.primary.lines = {community_messages().text("tui.interception.no_active_connection_selected")};
        } else if (!workspace.ready) {
            page.primary.lines = {community_messages().text("tui.interception.interception_is_unavailable_for_this_session"), community_messages().text("tui.interception.inspected_play_traffic_is_required")};
        } else {
            page.primary.lines = {workspace.armed ? community_messages().text("tui.interception.rule_armed_no_matching_packet_held_yet") : community_messages().text("tui.interception.no_packet_is_held")};
        }
    }

    if (workspace.last_decision) {
        page.primary.lines.push_back(community_messages().text("tui.interception.last_decision_sequence", {{"last_decision_action", workspace.last_decision->action}, {"last_decision_held_sequence", to_string(workspace.last_decision->held_sequence)}}));
    }

    if (workspace.last_write && workspace.last_write->held_sequence) {
        string result = community_messages().text("tui.interception.last_release_of_held", {{"last_write_held_sequence", to_string(*workspace.last_write->held_sequence)}});

        if (workspace.last_write->written) {
            result += community_messages().text("tui.interception.written_to_socket");
        } else {
            result += community_messages().text("tui.interception.failed", {{"last_write_error", workspace.last_write->error}});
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
        page.shortcuts = {community_messages().text("tui.interception.shift_tab_actions", {{"workspace_policy", policy_consequence(workspace.policy)}})};
        page.action_focus_hint = true;
    }

    const bool configure = session && workspace.ready && !workspace.held;
    const bool available = held && !input_active();
    page.actions = {
        {payload_modified() ? community_messages().text("tui.interception.f_forward_edited") : community_messages().text("tui.interception.f_forward_unchanged"), 'f', available, false, false, true},
        {community_messages().text("tui.interception.d_drop"), 'd', available, false, true},
        {community_messages().text("tui.interception.e_edit_hex"), 'e', available},
        {comparing ? community_messages().text("tui.interception.c_show_edited") : community_messages().text("tui.byteinspector.c_compare"), 'c', available, comparing},
        {community_messages().text("tui.interception.r_reset"), 'r', available && workspace.edited.has_value()},
        {community_messages().text("tui.model.u_bytes"), 'u', available},
        {community_messages().text("tui.interception.e_expression"), 'E', available},
        {community_messages().text("tui.interception.x_disable"), 'x', workspace.ready && (workspace.armed || held) && !input_active()}
    };

    if (!workspace.held) {
        page.actions = {
            {community_messages().text("tui.interception.r_configure_rule"), 'R', configure},
            {community_messages().text("tui.interception.a_advanced_rule"), 'a', configure},
            {community_messages().text("tui.interception.x_disable"), 'x', workspace.ready && workspace.armed}
        };
    }

    if (workspace.held && !comparing && !fields.fields.empty()) {
        page.primary = {};
        page.primary.list_key = "held-fields";
        page.primary.list_generation = workspace.held->sequence;
        page.primary.title = payload_modified() ? community_messages().text("tui.interception.packet_fields_modified_locally") : community_messages().text("tui.interception.held_original_packet_fields");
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

            page.primary.lines.push_back(field.path + " = " + terminal_text(field.value, 1024) + (modified ? community_messages().text("tui.interception.modified") : "") + (writable ? "" : community_messages().text("tui.interception.read_only")));
            const auto tone = modified ? TuiTone::Modified : writable ? TuiTone::Field : TuiTone::Muted;
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), tone}});
        }

        const auto& field = fields.fields[selected_field];
        page.secondary.title = community_messages().text("tui.interception.selected_field");
        page.secondary.lines = {community_messages().text("tui.interception.field", {{"field_path", field.path}}), community_messages().text("tui.interception.type", {{"field_type", field.type}})};

        for (const auto& original : original_fields.fields) {
            if (original.path == field.path) {
                page.secondary.lines.push_back(community_messages().text("tui.interception.original", {{"original_value", original.value}}));
                break;
            }
        }

        page.secondary.lines.push_back(community_messages().text("tui.interception.current", {{"field_value", field.value}}));
        const bool writable = fields.status == StructuredDecodeStatus::Complete && field.encoding && !packet_field_value_type(*field.encoding).empty();

        if (writable) {
            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " (" + number + ")");
            }

            const auto type = packet_field_value_type(*field.encoding);
            if (type == "boolean") {
                page.secondary.lines.push_back(community_messages().text("tui.interception.values_true_or_false"));
            } else if (type == "string") {
                page.secondary.lines.push_back(community_messages().text("tui.interception.strings_need_no_quotes"));
            }
        } else {
            page.secondary.lines.push_back(community_messages().text("tui.interception.structural_or_unsupported_encoding_use_raw_hex_editing"));
        }

        page.secondary.offset = detail_offset;
        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.primary_rows = std::min(size_t{4}, std::max(size_t{1}, tui_panel_rows(page, rows) / 3));
        page.resizable = true;
        page.shortcuts = {community_messages().text("tui.interception.shift_tab_actions", {{"workspace_policy", policy_consequence(workspace.policy)}})};
        page.actions.insert(page.actions.begin(), {community_messages().text("tui.interception.enter_edit_value"), '\r', held && writable && !input_active()});
    }

    if (rule_form) {
        page.primary.title = community_messages().text("tui.interception.rule_settings_local");
        page.primary.lines = {
            (rule_direction == PacketDirection::ClientToServer ? community_messages().text("tui.interception.direction_c2s_to_server") : community_messages().text("tui.interception.direction_s2c_to_client")),
            (rule_identifier.empty() ? community_messages().text("tui.interception.packet_id_not_selected") : community_messages().text("tui.interception.packet_id", {{"state", rule_identifier}})),
            (rule_hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.timeout_not_used_until_timed_hold") : community_messages().text("tui.interception.timeout_ms", {{"rule_timeout", rule_timeout}})),
            (rule_hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.hold_mode_hold_until_released") : community_messages().text("tui.interception.hold_mode_timed_hold")),
            community_messages().text("tui.interception.policy", {{"policy_label_rule_policy", policy_label(rule_policy)}})
        };
        page.primary.styles.clear();

        for (const auto& line : page.primary.lines) {
            page.primary.styles.push_back({{0, line.size(), TuiTone::Field}});
        }

        page.primary.selected = selected_rule_row;
        page.primary.wrap = false;
        page.primary.compact = true;
        page.shortcuts = {community_messages().text("tui.interception.arrows_select_enter_edits_esc_cancels_setup")};
        page.actions = {
            {community_messages().text("tui.model.d_direction"), 'd'},
            {community_messages().text("tui.interception.i_packet_id"), 'I'},
            {community_messages().text("tui.interception.t_timeout"), 'T'},
            {community_messages().text("tui.interception.h_hold_mode"), 'H'},
            {community_messages().text("tui.interception.p_policy"), 'P'},
            {community_messages().text("tui.interception.a_arm_once"), 'a', configure && !rule_identifier.empty(), false, true},
            {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}
        };

        if (rule_field != RuleField::None) {
            const string label = rule_field == RuleField::Identifier ? community_messages().text("tui.model.packet_id") : community_messages().text("tui.interception.timeout_ms_or_unlimited");
            const size_t available = columns > tui_character_column(label, label.size()) + 1 ? columns - tui_character_column(label, label.size()) - 1 : 0;
            page.prompt = label + tui_text_tail(input, available) + '_';
            page.shortcuts = {community_messages().text("tui.interception.enter_saves_setting_ctrl_u_clear_esc_back")};
            page.actions = {{community_messages().text("tui.interception.enter_save_setting"), '\r'}, {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}};
        }
    } else if (editing) {
        const string label = input_label();
        const size_t available = columns > tui_character_column(label, label.size()) + 1 ? columns - tui_character_column(label, label.size()) - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.shortcuts = {*editing == InterceptionAction::Arm ? community_messages().text("tui.interception.enter_arms_once_ctrl_u_clear_esc_cancel") : community_messages().text("tui.interception.enter_saves_locally_ctrl_u_clear_esc_cancel")};
        page.actions = {
            {*editing == InterceptionAction::Arm ? community_messages().text("tui.interception.enter_arm_once") : community_messages().text("tui.workspace.enter_apply"), '\r', true, false, *editing == InterceptionAction::Arm},
            {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}
        };
    } else if (confirmation) {
        page.prompt = community_messages().text("tui.interception.enter_reviewed_packet_sequence", {{"confirmation_label", confirmation_label()}, {"confirmed_sequence", to_string(confirmed_sequence)}});
        page.shortcuts = {community_messages().text("tui.interception.enter_confirm_esc_cancel")};
        page.actions = {
            {community_messages().text("tui.interception.enter_confirm"), '\r', true, false, *confirmation == InterceptionAction::Drop},
            {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}
        };
    }

    if (!workspace.held && !rule_form) {
        const auto browser = catalog.render(columns, rows, {});
        page.secondary = page.primary;

        if (workspace.ready) {
            page.secondary.lines.clear();
        }

        page.secondary.title = workspace.armed ? community_messages().text("tui.interception.active_interception_waiting") : community_messages().text("tui.interception.interception_target_local");
        const auto target = parse_interception_rule(rule);
        page.secondary.lines.push_back((target ? community_messages().text("tui.interception.prepared_target", {{"state", selector(target->direction, target->identifier)}}) : community_messages().text("tui.interception.prepared_target_manual_id_required")));

        if (target) {
            const MinecraftPacket packet{target->identifier, {}};
            const PacketContext context{browser_protocol.value_or(0), ProtocolState::Play, target->direction};
            page.secondary.lines.push_back(target->hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.hold_until_released") : community_messages().text("tui.interception.timed_hold_timeout_ms_after_a_match", {{"target_timeout_ms", to_string(target->timeout_ms)}}));
            page.secondary.lines.push_back(policy_label(target->policy));
            page.secondary.lines.push_back(policy_consequence(target->policy));
            page.secondary.lines.insert(page.secondary.lines.begin() + 1, community_messages().text("tui.interception.packet_play", {{"packet_context", packet_name(packet, context)}}));
            page.secondary.lines.push_back(workspace.ready ? community_messages().text("tui.interception.ready_to_review_and_arm") : community_messages().text("tui.interception.unavailable_inspected_play_connection_required"));
        }

        if (workspace.armed) {
            page.secondary.lines.insert(page.secondary.lines.begin(), (workspace.hold_mode == InterceptionHoldMode::UntilReleased ? community_messages().text("tui.interception.armed_target_hold_until_released", {{"workspace_identifier", selector(workspace.direction, workspace.identifier)}}) : community_messages().text("tui.interception.armed_target_timed_hold", {{"workspace_identifier", selector(workspace.direction, workspace.identifier)}})));
            page.secondary.lines.push_back(community_messages().text("tui.interception.browsing_prepares_another_target_it_does_not_change_the"));
        }

        page.secondary.lines.push_back(community_messages().text("tui.interception.one_match_only_expiry_overflow_forwards_originals_and_discards"));
        page.secondary.offset = detail_offset;
        page.primary = browser.primary;

        if (!page.primary.selected && !page.primary.lines.empty() && browser_protocol) {
            page.primary.lines.front() = community_messages().text("tui.interception.no_matching_catalog_types_c_clears_filters_a_enters");
        }

        if (!browser_protocol) {
            page.primary.title = community_messages().text("tui.help.one_shot_interception");
            page.primary.lines = {community_messages().text("tui.interception.select_a_connection_with_a_known_protocol_to_browse")};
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

        page.shortcuts = {community_messages().text("tui.interception.shift_tab_actions_arrows_select_target_enter_reviews_rule", {{"details_keys", "{ }"}})};
        page.action_focus_hint = true;

        if (!input_active()) {
            page.actions = {
                {community_messages().text("tui.interception.enter_review_rule"), '\r', configure && target.has_value(), false, false, true},
                {community_messages().text("tui.interception.search"), '/'},
                {community_messages().text("tui.model.d_direction"), 'd'},
                {community_messages().text("tui.interception.c_clear"), 'C'},
                {community_messages().text("tui.interception.h_hold_mode"), 'H', configure},
                {community_messages().text("tui.interception.p_policy"), 'P', configure},
                {community_messages().text("tui.interception.r_settings"), 'R', configure},
                {community_messages().text("tui.interception.a_manual_rule"), 'a', configure},
                {community_messages().text("tui.interception.x_disable"), 'x', workspace.ready && workspace.armed}
            };
        }

        if (!session && !browser_protocol && !workspace.armed && !input_active()) {
            page.primary.compact = true;
            page.secondary = {};
            page.status.clear();
            page.status_tones.clear();
            page.shortcuts.clear();
            page.resizable = false;
            page.action_focus_hint = false;
            std::erase_if(page.actions, [](const TuiAction& action) { return !action.enabled; });
        }

        if (searching) {
            page.prompt = community_messages().text("tui.interception.search_name_or_hex_id", {{"state", tui_text_tail(input, columns > 25 ? columns - 25 : 0)}});
            page.shortcuts = {community_messages().text("tui.interception.enter_applies_search_esc_cancels")};
            page.actions = {{community_messages().text("tui.interception.enter_search"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
        }
    }

    if (confirmation) {
        page.secondary.title = community_messages().text("tui.interception.review_decision");
        page.secondary.lines = {community_messages().text("tui.interception.action", {{"confirmation_label", confirmation_label()}}), community_messages().text("tui.interception.policy_2", {{"workspace_policy", policy_label(workspace.policy)}})};

        if (workspace.held) {
            page.secondary.lines.push_back(workspace.policy == InterceptionPolicy::PreserveOrder ?
                community_messages().text("tui.interception.buffered_following_packets_release_unchanged") : community_messages().text("tui.interception.later_packets_already_continue_independently_no_following_queue_to"));
            if (*confirmation == InterceptionAction::Disable && workspace.edited) {
                page.secondary.lines.push_back(community_messages().text("tui.interception.local_edits_will_be_discarded_the_held_original_will"));
            }
        } else {
            page.secondary.lines.push_back(community_messages().text("tui.interception.stop_waiting_for_a_match_no_packet_is_held"));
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
        return community_messages().text("tui.model.unavailable");
    }

    if (workspace.held) {
        return community_messages().text("tui.interception.held_2");
    }

    if (workspace.armed) {
        return community_messages().text("tui.interception.armed_one_shot");
    }

    return parse_interception_rule(rule) ? community_messages().text("tui.interception.prepared_not_armed") : community_messages().text("tui.interception.disabled");
}

string TuiInterception::input_label() const {
    if (*editing == InterceptionAction::Arm) {
        return community_messages().text("tui.interception.rule");
    }

    if (*editing == InterceptionAction::Edit) {
        return community_messages().text("tui.interception.hex");
    }

    return typed_field ? community_messages().text("tui.interception.set", {{"typed_field_path", typed_field->path}}) : community_messages().text("tui.byteinspector.field_2");
}

bool TuiInterception::payload_modified() const {
    return workspace.held && workspace.edited && workspace.edited->payload != workspace.held->packet.payload;
}

string TuiInterception::confirmation_label() const {
    if (*confirmation == InterceptionAction::Drop) {
        return community_messages().text("tui.interception.drop_held_packet");
    }

    if (*confirmation == InterceptionAction::Disable) {
        return workspace.held ? community_messages().text("tui.interception.disable_forward_original") : community_messages().text("tui.interception.disable_rule");
    }

    return payload_modified() ? community_messages().text("tui.interception.forward_edited") : community_messages().text("tui.interception.forward_original");
}

}
