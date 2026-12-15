// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiTestResults.hpp"

#include "ui/localization/Localization.hpp"

#include "control/PacketInspection.hpp"
#include "control/PacketVariantInspection.hpp"

#include <algorithm>

namespace m1tmc {

using std::min;
using std::size_t;
using std::string;
using std::to_string;

TuiPage TuiTestResults::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    if (inspector.visible) {
        return inspector.render(rows, columns, byte_pane, toolbar);
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.stacked = columns < 110;
    page.title = community_messages().text("tui.campaigns.runs_saved_results_read_only");
    page.status.push_back(view == View::Files ? community_messages().text("tui.campaigns.folder", {{"filename_string", directory.filename().string()}}) : community_messages().text("tui.campaigns.saved_file", {{"current_label", current_label}}));
    string detail;
    page.primary.title = community_messages().text("tui.campaigns.saved_files");
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    page.primary.focused = true;

    if (view == View::Files) {
        page.primary.double_click_opens = true;

        for (size_t row = 0; row < files.size(); ++row) {
            page.primary.lines.push_back(technical ? files[row].filename().string() : file_labels[row]);
        }

        if (files.empty()) {
            page.primary.selectable = false;
            page.primary.double_click_opens = false;
            page.primary.compact = true;
            if (directory_error.empty()) {
                page.primary.lines = {filter.empty() ? community_messages().text("tui.campaigns.no_saved_results_use_save_results_in_packet_experiments") : community_messages().text("tui.campaigns.no_filenames_match_x_clears_the_filter")};
            } else {
                page.primary.lines = wrap_terminal_lines(directory_error, columns > 4 ? columns - 4 : 1);
            }
        }

        if (selected < files.size()) {
            detail = preview ? investigation_summary(*preview) : community_messages().text("tui.campaigns.selected_file_cannot_be_opened", {{"preview_error", preview_error}});
        }
    } else if (view == View::Variants && variants) {
        page.title = community_messages().text("tui.campaigns.runs_saved_variants_read_only");
        page.status.front() = community_messages().text("tui.campaigns.generated_cases_no_execution_result", {{"source_context", packet_name(variants->source.packet, variants->source.context)}}, variants->cases.size());
        page.primary.title = community_messages().text("tui.campaigns.saved_candidates");
        page.primary.selected = selected_case;

        for (const auto& item : variants->cases) {
            page.primary.lines.push_back(community_messages().text("tui.campaigns.case", {{"item_index", to_string(item.index)}, {"item_status", string(packet_variant_status_name(item.status))}, {"item_change", item.change}}));
        }

        detail = technical ? describe_packet_variant_case(*variants, selected_case + 1) : describe_packet_variant_changes(*variants, selected_case + 1);
    } else if (view == View::Run && current) {
        const auto& item = current->cases[selected_case];
        page.status.front() = (current->session_closed ? community_messages().text("tui.campaigns.saved_experiment_recorded_state_connection_closed", {{"current_run_id", to_string(current->run_id)}, {"current_status", string(packet_test_run_status_name(current->status))}}) : community_messages().text("tui.campaigns.saved_experiment_recorded_state_2", {{"current_run_id", to_string(current->run_id)}, {"current_status", string(packet_test_run_status_name(current->status))}}));
        const auto summary = tui_test_run_summary(*current);
        page.status.insert(page.status.end(), summary.begin(), summary.end());
        page.primary.selected = selected_case;

        if (responses) {
            page.title = community_messages().text("tui.campaigns.runs_subsequent_traffic_case_read_only", {{"item_index", to_string(item.index)}});
            page.primary.title = community_messages().text("tui.campaigns.subsequent_traffic_retained_sequence");
            page.primary.selected = selected_response;

            for (const auto& response : item.responses.packets) {
                page.primary.lines.push_back('#' + to_string(response.sequence) + ' ' + packet_name(response.packet, response.context));
            }

            detail = tui_observation_summary(item.responses);

            if (selected_response < item.responses.packets.size()) {
                detail = describe_test_run_response(item.responses.packets[selected_response]);
            }
        } else {
            page.primary.title = community_messages().text("tui.campaigns.cases_saved_write_results");
            page.primary.heading = tui_pad_columns(community_messages().text("tui.table.case"), 6) + tui_pad_columns(community_messages().text("tui.table.write_state"), 19) + community_messages().text("tui.table.observed");

            for (const auto& candidate : current->cases) {
                const auto index = to_string(candidate.index);
                const string state(tui_test_run_case_label(candidate.status));
                page.primary.lines.push_back(tui_pad_columns(index, 6) + tui_pad_columns(state, 19) +
                    to_string(candidate.responses.observed_packets));
                page.primary.styles.push_back({{0, index.size(), TuiTone::Muted}, {6, tui_pad_columns(state, 19).size(), tui_test_run_case_tone(candidate.status)}});
            }

            if (technical) {
                detail = community_messages().text("tui.campaigns.file_4", {{"current_file_string", current_file.string()}, {"item_index", describe_packet_test_run(*current, item.index)}});
            } else {
                detail = tui_test_run_case_summary(item);

                if (item.packet) {
                    detail += community_messages().text("tui.campaigns.variant_bytes", {{"current_context", packet_name(*item.packet, current->context)}, {"packet_payload_count", to_string(item.packet->payload.size())}});
                }
            }
        }
    } else if (view == View::Comparison && current && baseline) {
        page.title = community_messages().text("tui.campaigns.runs_comparison_read_only");
        page.status.front() = community_messages().text("tui.campaigns.before_after", {{"baseline_label", baseline_label}, {"current_label", current_label}});
        detail = describe_packet_test_run_comparison(*baseline, *current);

        if (technical) {
            detail = community_messages().text("tui.campaigns.before_file_after_file", {{"baseline_file_string", baseline_file.string()}, {"current_file_string", current_file.string()}, {"detail", detail}});
        }
    } else if (view == View::Settings && settings) {
        page.title = community_messages().text("tui.campaigns.runs_experiment_settings_read_only");
        const auto& options = settings->options;
        detail = community_messages().text("tui.campaigns.recipe_range_delay_ms_observe_after_write_ms_write", {{"settings_recipe", packet_variation_settings_text(settings->recipe)}, {"options_first_case", to_string(options.first_case)}, {"options_last_case", to_string(options.last_case)}, {"options_delay_ms", to_string(options.delay_ms)}, {"options_response_ms", to_string(options.response_ms)}, {"options_write_timeout_ms", to_string(options.write_timeout_ms)}});
    }

    if (view == View::Files && technical) {
        if (!detail.empty()) {
            detail += "\n";
        }

        detail += community_messages().text("tui.campaigns.directory", {{"directory_string", directory.string()}});

        if (selected < files.size()) {
            detail += community_messages().text("tui.campaigns.file_5", {{"selected_string", files[selected].string()}});
        }
    }

    if (!detail.empty()) {
        if (technical) {
            page.secondary.title = community_messages().text("tui.campaigns.technical_evidence");
        } else {
            page.secondary.title = view == View::Files ? community_messages().text("tui.campaigns.selected_investigation") : community_messages().text("tui.campaigns.selected_case_overview");
        }

        page.secondary.lines = wrap_terminal_lines(detail, 4096);
    }

    page.secondary.offset = detail_offset;
    page.resizable = !page.secondary.title.empty();
    page.primary_columns = std::max(size_t{36}, columns * 40 / 100);

    if (page.primary.lines.empty() && view != View::Files) {
        page.primary = page.secondary;
        page.secondary = {};
    }

    page.message = message;
    if (view == View::Files && !files.empty() && !directory_error.empty()) {
        page.status.push_back(directory_error);
        page.status_tones.resize(page.status.size(), TuiTone::Muted);
        page.status_tones.back() = TuiTone::Error;
    }
    page.shortcuts = {community_messages().text("tui.campaigns.j_k_select_details_esc_packets_saved_files_cannot")};

    if (view == View::Files) {
        if (files.empty()) {
            page.shortcuts.clear();
        } else {
            page.shortcuts = {community_messages().text("tui.campaigns.click_selects_double_click_enter_opens_saved_files_are")};
        }
    }

    if (current && view != View::Files) {
        page.sections = {
            {community_messages().text("tui.campaigns.1_cases"), '1', true, view == View::Run && !responses},
            {community_messages().text("tui.campaigns.2_subsequent_traffic"), '2', true, view == View::Run && responses},
            {community_messages().text("tui.campaigns.3_compare"), '3', baseline.has_value(), view == View::Comparison}
        };
    }

    page.actions = {{community_messages().text("tui.campaigns.o_open_path"), 'o'}, {community_messages().text("tui.campaigns.d_choose_directory"), 'D'}, {view == View::Files ? community_messages().text("tui.campaigns.l_refresh_files") : community_messages().text("tui.campaigns.l_saved_files"), 'l'}};

    if (view == View::Files) {
        page.actions.insert(page.actions.begin(), {community_messages().text("tui.campaigns.enter_open_file"), '\r', !files.empty()});
        page.actions.push_back({community_messages().text("tui.campaigns.filter_files"), '/'});

        if (!filter.empty()) {
            page.actions.push_back({community_messages().text("tui.terminallog.x_clear_filter"), 'x'});
        }
    } else if (current) {
        page.actions.push_back({community_messages().text("tui.campaigns.b_set_baseline"), 'b'});
        page.actions.push_back({community_messages().text("tui.campaigns.b_clear_baseline"), 'B', baseline.has_value()});
        page.actions.push_back({view == View::Comparison ? community_messages().text("tui.campaigns.c_test_cases") : community_messages().text("tui.campaigns.c_compare_results"), 'c', baseline.has_value()});

        if (view == View::Run) {
            page.actions.push_back({responses ? community_messages().text("tui.campaigns.v_test_cases") : community_messages().text("tui.campaigns.v_subsequent_traffic"), 'v'});
            const auto& item = current->cases[selected_case];
            const bool inspectable = responses ?
                selected_response < item.responses.packets.size() && !item.responses.packets[selected_response].payload_truncated :
                item.packet.has_value();
            page.actions.push_back({community_messages().text("tui.campaigns.u_inspect_bytes"), 'u', inspectable});
        }
    }

    if (view == View::Variants && variants) {
        page.actions.push_back({community_messages().text("tui.campaigns.u_candidate_bytes"), 'u', variants->cases[selected_case].packet.has_value()});
        page.actions.push_back({community_messages().text("tui.campaigns.a_original_bytes"), 'a'});
    }

    page.actions.push_back({community_messages().text("tui.campaigns.y_copy_details"), 'y', view != View::Files || !files.empty()});
    page.actions.push_back({technical ? community_messages().text("tui.campaigns.i_overview") : community_messages().text("tui.campaigns.i_technical_details"), 'i'});

    if (view == View::Files && files.empty()) {
        std::erase_if(page.actions, [](const TuiAction& action) { return !action.enabled; });
    }

    if (editing != Input::None) {
        string label = community_messages().text("tui.campaigns.directory_2");

        if (editing == Input::Filter) {
            label = community_messages().text("tui.campaigns.file_filter");
        } else if (editing == Input::File) {
            label = community_messages().text("tui.campaigns.open_path");
        }

        const size_t available = columns > tui_character_column(label, label.size()) ? columns - tui_character_column(label, label.size()) : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{community_messages().text("tui.documenteditor.enter_open"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    }

    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

string TuiTestResults::investigation_summary(const SavedPacketInvestigation& investigation) {
    if (const auto* run = std::get_if<PacketTestRunSnapshot>(&investigation)) {
        string result = community_messages().text("tui.campaigns.run", {{"run_run_id", to_string(run->run_id)}, {"run_status", string(packet_test_run_status_name(run->status))}});
        const auto candidate = std::ranges::find_if(run->cases, [](const auto& item) {
            return item.packet.has_value();
        });
        result += (candidate == run->cases.end() ? community_messages().text("tui.campaigns.candidate_payload_unavailable_protocol", {{"context_protocol_version", to_string(run->context.protocol_version)}}) : community_messages().text("tui.campaigns.protocol", {{"state", packet_name(*candidate->packet, run->context)}, {"context_protocol_version", to_string(run->context.protocol_version)}}));
        for (const auto& line : tui_test_run_summary(*run)) {
            result += community_messages().text("tui.campaigns.summary", {{"line", line}});
        }

        return community_messages().text("tui.campaigns.historical_observations_server_acceptance_is_unverified", {{"result", result}});
    }

    if (const auto* settings = std::get_if<PacketTestRunSettings>(&investigation)) {
        return community_messages().text("tui.campaigns.experiment_settings_cases_delay_ms_settings_prepare_a_future", {{"settings_recipe", packet_variation_settings_text(settings->recipe)}, {"options_first_case", to_string(settings->options.first_case)}, {"options_last_case", to_string(settings->options.last_case)}, {"options_delay_ms", to_string(settings->options.delay_ms)}});
    }

    const auto& variants = std::get<PacketVariantBatch>(investigation);

    return community_messages().text("tui.campaigns.generated_variants_cases_local_preview_archive_no_execution_result", {{"source_context", packet_name(variants.source.packet, variants.source.context)}, {"variants_cases_count", to_string(variants.cases.size())}, {"variants_recipe", packet_variation_settings_text(variants.recipe)}});
}

}
