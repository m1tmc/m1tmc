// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiPacketTesting.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketVariantInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::to_string;

TuiPage TuiPacketTesting::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    refresh_test_run();

    if (inspector.visible) {
        return inspector.render(rows, columns, byte_pane, toolbar);
    }

    TuiPage page;
    page.investigation = true;
    page.title = community_messages().text("tui.mutations.packet_experiments_variants");

    if (source) {
        page.status.push_back(community_messages().text("tui.mutations.repeater_draft", {{"source_id", to_string(source->id)}, {"source_context", packet_name(source->packet, source->context)}}));
    }

    if (form != Form::None) {
        render_controls(page, columns);
        page.message = message;
        page.message_tone = TuiTone::Error;
        return page;
    }

    page.primary.title = community_messages().text("tui.mutations.test_cases");
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.selected = selected;
    page.primary.selectable = batch.has_value();
    page.stacked = columns < 110;
    page.primary_columns = columns * 55 / 100;
    string description = detail;
    const auto* active_case = selected_test_run_case();

    if (test_run) {
        page.title = community_messages().text("tui.mutations.packet_experiments_run", {{"campaign_run_id", to_string(test_run->run_id)}, {"campaign_status", string(packet_test_run_status_name(test_run->status))}});
        page.status = tui_test_run_summary(*test_run);
        page.status.push_back(community_messages().text("tui.mutations.preview_cases_not_selected", {{"batch_cases_count", to_string(batch->cases.size())}, {"campaign_cases_count", to_string(batch->cases.size() - test_run->cases.size())}}));

        if (active_case) {
            description = community_messages().text("tui.mutations.summary", {{"tui_experiment_case_summary_active_case", tui_test_run_case_summary(*active_case)}, {"description", description}});
        } else {
            description = community_messages().text("tui.mutations.not_selected_for_this_run_no_transmission_attempted", {{"description", description}});
        }
    } else if (batch) {
        size_t invalid = 0;

        for (const auto& item : batch->cases) {
            if (!packet_variant_can_stage(item)) {
                ++invalid;
            }
        }

        page.status.push_back(community_messages().text("tui.mutations.preview_cases_invalid", {{"batch_cases_count", to_string(batch->cases.size())}, {"invalid", to_string(invalid)}}));
    }

    if (viewing_responses && active_case) {
        page.primary.title = community_messages().text("tui.campaigns.subsequent_traffic_retained_sequence");
        page.primary.selected = selected_response;

        for (const auto& response : active_case->responses.packets) {
            page.primary.lines.push_back('#' + to_string(response.sequence) + ' ' + packet_name(response.packet, response.context));
        }

        description = tui_observation_summary(active_case->responses);

        if (const auto response = selected_test_run_response()) {
            description = describe_test_run_response(*response);
        }
    } else if (batch) {
        page.primary.heading = tui_pad_columns(community_messages().text("tui.table.test_case"), 10) + tui_pad_columns(community_messages().text("tui.table.check"), 14) + tui_pad_columns(community_messages().text("tui.table.result"), 19) + community_messages().text("tui.table.change");
        const auto options = selected_options();

        for (const auto& item : batch->cases) {
            const PacketTestRunCase* sent = nullptr;

            if (test_run) {
                const auto found = std::ranges::find(test_run->cases, item.index, &PacketTestRunCase::index);

                if (found != test_run->cases.end()) {
                    sent = &*found;
                }
            }

            const bool executed = sent != nullptr;
            const bool included = test_run ? executed : item.index >= options.first_case && item.index <= options.last_case;
            const auto index = to_string(item.index);
            string check;
            TuiTone tone = TuiTone::Value;

            switch (item.status) {
                case PacketVariantStatus::Rejected:
                    check = community_messages().text("tui.mutations.invalid_edit");
                    tone = TuiTone::Error;
                    break;
                case PacketVariantStatus::Opaque:
                    check = community_messages().text("tui.mutations.raw_layout");
                    tone = TuiTone::Modified;
                    break;
                case PacketVariantStatus::Unchanged:
                    check = community_messages().text("tui.mutations.unchanged");
                    break;
                default:
                    check = community_messages().text("tui.mutations.schema_valid");
                    break;
            }

            string state = test_run ? community_messages().text("tui.mutations.not_selected") : community_messages().text("tui.mutations.not_run");

            if (executed) {
                state = tui_test_run_case_label(sent->status);
            }
            const auto prefix = string(included ? "[x]  " : "[ ]  ") + tui_pad_columns(index, 5);
            const auto check_cell = tui_pad_columns(check, 14);
            const auto state_cell = tui_pad_columns(state, 19);
            page.primary.lines.push_back(prefix + check_cell + state_cell + item.change);
            page.primary.styles.push_back({
                {0, 3, included ? TuiTone::Accent : TuiTone::Muted},
                {prefix.size(), check_cell.size(), tone},
                {prefix.size() + check_cell.size(), state_cell.size(), executed ? tui_test_run_case_tone(sent->status) : TuiTone::Muted}
            });
        }
    }

    const bool running = program_running();
    const auto candidate = batch && selected < batch->cases.size() ? &batch->cases[selected] : nullptr;
    const auto response = selected_test_run_response();
    page.actions = {
        {community_messages().text("tui.mutations.n_configure_variants"), 'N', !running},
        {community_messages().text("tui.mutations.s_test_selection"), 's', candidate && !running && !viewing_responses},
        {community_messages().text("tui.mutations.r_run_experiment"), 'r', candidate && !running && !viewing_responses && static_cast<bool>(access.run)},
        {community_messages().text("tui.mutations.x_stop"), 'x', running && static_cast<bool>(access.stop)},
        {viewing_responses ? community_messages().text("tui.campaigns.v_test_cases") : community_messages().text("tui.mutations.v_traffic"), 'v', active_case != nullptr},
        {community_messages().text("tui.mutations.o_original_bytes"), 'o', candidate && !viewing_responses},
        {community_messages().text("tui.model.u_bytes"), 'u', viewing_responses ? response && !response->payload_truncated : candidate && candidate->packet.has_value()},
        {technical ? community_messages().text("tui.campaigns.i_overview") : community_messages().text("tui.campaigns.i_technical_details"), 'i', batch.has_value()},
        {community_messages().text("tui.mutations.e_save_results"), 'E', test_run.has_value()}
    };

    if (technical) {
        page.actions.insert(page.actions.end(), {
            {community_messages().text("tui.mutations.d_copy_to_draft"), 'd', candidate && !viewing_responses && packet_variant_can_stage(*candidate) && static_cast<bool>(access.stage)},
            {community_messages().text("tui.mutations.g_advanced_recipe"), 'g', !running},
            {community_messages().text("tui.mutations.t_advanced_timing"), 't', !running},
            {community_messages().text("tui.mutations.r_advanced_run"), 'R', candidate && !running},
            {community_messages().text("tui.mutations.p_save_settings"), 'p'},
            {community_messages().text("tui.mutations.l_load_settings"), 'l', !running},
            {community_messages().text("tui.mutations.w_json"), 'w', batch.has_value()},
            {community_messages().text("tui.mutations.s_script"), 'S', batch.has_value()}
        });
    }

    std::erase_if(page.actions, [](const TuiAction& action) { return !action.enabled; });

    if (page.primary.lines.empty()) {
        page.primary.selectable = false;
        page.primary.selected.reset();
        page.primary.compact = true;
        page.primary.lines = {viewing_responses ? community_messages().text("tui.mutations.no_retained_packets_in_this_observation_window") : community_messages().text("tui.mutations.no_variants_yet_configure_what_to_change")};
    }

    if (batch) {
        page.secondary.title = technical ? community_messages().text("tui.campaigns.technical_evidence") : community_messages().text("tui.campaigns.selected_case_overview");
        page.secondary.offset = detail_offset;
        page.secondary.lines = wrap_terminal_lines(description, 4096);
        const auto table_rows = page.primary.lines.size() + (page.primary.heading.empty() ? 0 : 1);
        page.primary_rows = min({table_rows, size_t{6}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    }

    page.message = message;
    page.shortcuts = {running
        ? community_messages().text("tui.mutations.arrows_select_details_esc_repeater_stops_experiment", {{"details_keys", "{ }"}})
        : community_messages().text("tui.mutations.preview_shortcuts", {{"details_keys", "{ }"}})};

    if (editing != Input::None) {
        string label;

        switch (editing) {
            case Input::Recipe:
                label = community_messages().text("tui.mutations.advanced_recipe");
                break;
            case Input::TestRun:
                label = community_messages().text("tui.mutations.advanced_run_first_last_delay_ms_observe_ms");
                break;
            case Input::Timing:
                label = community_messages().text("tui.mutations.advanced_settings_first_last_delay_ms_observe_ms");
                break;
            case Input::ScriptPath:
                label = community_messages().text("tui.mutations.script_path");
                break;
            case Input::EvidencePath:
                label = community_messages().text("tui.mutations.save_results_to");
                break;
            case Input::SettingsSave:
                label = community_messages().text("tui.mutations.save_settings_to");
                break;
            case Input::SettingsLoad:
                label = community_messages().text("tui.mutations.load_settings_from");
                break;
            default:
                label = community_messages().text("tui.mutations.json_path");
                break;
        }

        const size_t available = columns > tui_character_column(label, label.size()) + 1 ? columns - tui_character_column(label, label.size()) - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.actions = {{editing == Input::TestRun ? community_messages().text("tui.mutations.enter_review_run") : community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {editing == Input::TestRun ? community_messages().text("tui.mutations.enter_reviews_selected_cases_final_confirmation_starts_sending") : community_messages().text("tui.mutations.enter_applies_locally_ctrl_u_clear_esc_cancel")};
    }

    return page;
}

void TuiPacketTesting::render_controls(TuiPage& page, size_t columns) {
    page.primary.compact = true;
    page.primary.focused = true;
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = control_row;
    page.shortcuts = {community_messages().text("tui.mutations.arrows_tab_select_enter_edits_esc_back")};

    if (form == Form::Variation) {
        page.primary.title = community_messages().text("tui.mutations.create_variants_local");
        page.sections = {
            {community_messages().text("tui.mutations.1_field_values"), '1', !fields.empty(), variation == PacketVariationMode::FieldValues},
            {community_messages().text("tui.mutations.2_boundary_values"), '2', !fields.empty(), variation == PacketVariationMode::FieldBoundaries},
            {community_messages().text("tui.mutations.3_raw_bytes"), '3', true, variation == PacketVariationMode::ByteXor}
        };

        if (variation == PacketVariationMode::ByteXor) {
            page.primary.lines = {
                community_messages().text("tui.mutations.variants", {{"byte_count", byte_count}}),
                community_messages().text("tui.mutations.random_seed", {{"byte_seed", byte_seed}}),
                (byte_offset.empty() ? community_messages().text("tui.mutations.byte_offset_any_payload_byte") : community_messages().text("tui.mutations.byte_offset", {{"state", byte_offset}}))
            };
            page.status.push_back(community_messages().text("tui.mutations.advanced_change_one_payload_byte_per_variant_deterministic_seed"));

            if (fields.empty()) {
                page.status.push_back(community_messages().text("tui.mutations.no_fully_decoded_editable_fields_raw_byte_variants_are"));
            }
        } else {
            page.primary.lines = {community_messages().text("tui.mutations.field", {{"selected_field_path", fields[selected_field].path}})};

            if (variation == PacketVariationMode::FieldValues) {
                page.primary.lines.push_back(community_messages().text("tui.mutations.values", {{"values", values}}));
                page.status.push_back(community_messages().text("tui.mutations.one_variant_per_value_json_quotes_preserve_commas_inside"));
            } else {
                page.status.push_back(community_messages().text("tui.mutations.generate_supported_numeric_boolean_boundary_values_including_invalid_cases"));
            }
        }

        const bool source_available = source && !source->packet.payload.empty() && source->packet.payload.size() <= MAXIMUM_VARIATION_PAYLOAD;

        if (!source_available) {
            page.status.push_back(community_messages().text("tui.mutationscontrols.source_must_contain_1_payload_bytes", {{"maximum_mutation_payload", to_string(MAXIMUM_VARIATION_PAYLOAD)}}));
        }

        page.actions = {
            {community_messages().text("tui.mutations.enter_edit"), '\r'},
            {community_messages().text("tui.mutations.g_generate_variants"), 'G', source_available && static_cast<bool>(access.generate)},
            {community_messages().text("tui.mutations.g_advanced_recipe"), 'g'},
            {community_messages().text("tui.mutations.l_load_settings"), 'l'},
            {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}
        };
    } else if (form == Form::Fields) {
        page.primary.title = community_messages().text("tui.mutations.choose_a_field");
        page.primary.selected = selected_field;

        for (const auto& field : fields) {
            page.primary.lines.push_back(field.path + " = " + field.value);
        }

        if (selected_field < fields.size()) {
            const auto& field = fields[selected_field];
            page.secondary.title = community_messages().text("tui.interception.selected_field");
            page.secondary.lines = {
                community_messages().text("tui.mutations.path", {{"field_path", field.path}}),
                community_messages().text("tui.interception.type", {{"field_type", field.type}}),
                community_messages().text("tui.mutations.original", {{"field_value", field.value}}),
                community_messages().text("tui.mutations.payload_range_bytes", {{"field_offset", to_string(field.offset)}, {"field_length", to_string(field.length)}})
            };

            for (const auto& [number, label] : field.encoding->choices) {
                page.secondary.lines.push_back(label + " = " + number);
            }

            page.stacked = columns < 110;
            page.primary_columns = columns / 2;
        }

        page.actions = {{community_messages().text("tui.mutations.enter_use_field"), '\r'}, {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}};
    } else {
        const auto options = selected_options();
        page.primary.title = community_messages().text("tui.mutations.run_experiment_settings");
        page.sections = {
            {community_messages().text("tui.mutations.1_current_case"), '1', true, selection == Selection::Current},
            {community_messages().text("tui.mutations.2_all_cases"), '2', true, selection == Selection::All},
            {community_messages().text("tui.mutations.3_case_range"), '3', true, selection == Selection::Range}
        };
        string scope = community_messages().text("tui.mutations.case_range");

        if (selection == Selection::Current) {
            scope = community_messages().text("tui.mutations.current_case", {{"options_first_case", to_string(options.first_case)}});
        } else if (selection == Selection::All) {
            scope = community_messages().text("tui.mutations.all_generated_cases");
        }
        const auto first = selection == Selection::Range ? execution[0] : to_string(options.first_case);
        const auto last = selection == Selection::Range ? execution[1] : to_string(options.last_case);
        page.primary.lines = {
            community_messages().text("tui.mutations.test_cases_2", {{"scope", scope}}),
            community_messages().text("tui.mutations.first_case", {{"first", first}}),
            community_messages().text("tui.mutations.last_case", {{"last", last}}),
            community_messages().text("tui.mutations.delay_ms", {{"execution", execution[2]}}),
            community_messages().text("tui.mutations.observe_after_ms", {{"execution", execution[3]}}),
            community_messages().text("tui.mutations.write_timeout_ms", {{"execution", execution[4]}})
        };
        page.primary.styles.resize(6);

        if (selection != Selection::Range) {
            page.primary.styles[1] = {{0, page.primary.lines[1].size(), TuiTone::Muted}};
            page.primary.styles[2] = {{0, page.primary.lines[2].size(), TuiTone::Muted}};
        }

        page.status.push_back(community_messages().text("tui.mutations.invalid_cases_are_skipped_stop_cancels_future_cases_queued"));
        const auto configured = configured_execution();
        const size_t sendable = configured ? sendable_cases(*configured) : 0;
        page.secondary.title = configured ? community_messages().text("tui.mutations.selection_summary") : community_messages().text("tui.mutations.check_settings");

        if (!configured) {
            page.secondary.lines = {configured.error()};
            page.secondary.styles = {{{0, configured.error().size(), TuiTone::Error}}};
        } else {
            page.secondary.lines = {
                community_messages().text("tui.mutations.sendable_variants_skipped", {{"sendable", to_string(sendable)}, {"first_case_sendable", to_string(configured->last_case - configured->first_case + 1 - sendable)}}),
                community_messages().text("tui.mutations.review_run_opens_the_final_transmission_confirmation"),
                community_messages().text("tui.mutations.socket_writes_and_subsequent_traffic_do_not_prove_server")
            };
        }

        page.stacked = columns < 110;
        page.primary_columns = columns / 2;
        page.actions = {
            {community_messages().text("tui.mutations.enter_change"), '\r'},
            {community_messages().text("tui.mutations.s_apply_selection"), 's'},
            {community_messages().text("tui.mutations.c_review_run"), 'c', sendable && static_cast<bool>(access.run)},
            {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}
        };
    }

    if (editing == Input::Control) {
        const auto separator = page.primary.lines[control_row].find("    ");
        const string label = page.primary.lines[control_row].substr(0, separator) + ": ";
        page.prompt = tui_input_prompt(label, input, input_cursor, columns);
        page.primary.lines[control_row] = page.prompt;
        page.actions = {{community_messages().text("tui.mutations.enter_apply_locally"), '\r'}, {community_messages().text("tui.mutations.esc_cancel_edit"), TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {community_messages().text("tui.mutations.enter_applies_locally_ctrl_u_clear_esc_cancels_edit")};
    } else if (editing == Input::Confirmation && reviewed_options) {
        const auto& options = *reviewed_options;
        size_t invalid = 0;

        for (const auto& item : batch->cases) {
            if (item.index >= options.first_case && item.index <= options.last_case && !packet_variant_can_stage(item)) {
                ++invalid;
            }
        }

        page.secondary = {};
        page.primary.title = community_messages().text("tui.mutations.confirm_experiment_sends_live_traffic");
        page.sections.clear();
        page.primary.selectable = false;
        page.primary.selected.reset();
        page.primary.lines = {
            community_messages().text("tui.mutations.selected_cases", {{"options_first_case", to_string(options.first_case)}, {"options_last_case", to_string(options.last_case)}}),
            community_messages().text("tui.mutations.invalid_cases_skipped", {{"invalid", to_string(invalid)}}),
            community_messages().text("tui.mutations.delay_ms_2", {{"options_delay_ms", to_string(options.delay_ms)}}),
            community_messages().text("tui.mutations.observation_ms", {{"options_response_ms", to_string(options.response_ms)}}),
            community_messages().text("tui.mutations.write_timeout_ms_2", {{"options_write_timeout_ms", to_string(options.write_timeout_ms)}})
        };
        page.primary.styles.clear();
        page.actions = {{community_messages().text("tui.mutations.enter_start_experiment"), '\r', static_cast<bool>(access.run), false, true}, {community_messages().text("tui.documenteditor.esc_back"), TERMINAL_KEY_ESCAPE}};
        page.shortcuts = {community_messages().text("tui.mutations.enter_runs_the_selected_cases_esc_cancels")};
    }
}

}
