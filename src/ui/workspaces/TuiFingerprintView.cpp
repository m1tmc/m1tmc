// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiFingerprint.hpp"

#include "ui/localization/Localization.hpp"

#include "control/FingerprintInspection.hpp"
#include "research/CommandEvidence.hpp"
#include "ui/components/TuiLayout.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <sstream>
#include <iomanip>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::getline;
using std::istringstream;
using std::min;
using std::ostringstream;
using std::pair;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

string kind_description(FingerprintFindingKind kind) {
    switch (kind) {
        case FingerprintFindingKind::Observed:
            return community_messages().text("tui.fingerprint.a_value_or_pattern_received_in_original_server_traffic");
        case FingerprintFindingKind::Advertised:
            return community_messages().text("tui.fingerprint.the_server_advertised_this_value_it_may_be_customized");
        case FingerprintFindingKind::Inferred:
            return community_messages().text("tui.fingerprint.a_candidate_explanation_of_retained_evidence_implementation_and_installation");
        case FingerprintFindingKind::Conflict:
            return community_messages().text("tui.fingerprint.different_values_appeared_in_one_source_session_inspect_the");
    }

    return {};
}

vector<string> lines(string_view text) {
    vector<string> result;
    istringstream input{string(text)};

    for (string line; getline(input, line);) {
        result.push_back(std::move(line));
    }

    return result;
}

}

TuiPage TuiFingerprint::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    if (comparing && comparison && !input_active()) {
        return render_comparison(rows, columns);
    }

    if (inspector.visible) {
        auto page = inspector.render(rows, columns, byte_pane, toolbar);

        if (pinned && pinned->first.context.state != ProtocolState::Play) {
            string name = "custom_payload | state=configuration";

            if (pinned->first.context.state == ProtocolState::Status) {
                name = "status_response | state=status";
            }

            page.status.front() = community_messages().text("tui.fingerprint.name_s2c_protocol_payload_bytes", {{"name", name}, {"context_protocol_version", to_string(pinned->first.context.protocol_version)}, {"sample_payload_count", to_string(pinned->sample.payload.size())}});
        }

        page.actions = {{community_messages().text("tui.fingerprint.u_details"), 'u'}, {community_messages().text("tui.fingerprint.r_request_bytes"), 'r'}, {community_messages().text("tui.fingerprint.b_back"), 'b'}};
        page.shortcuts = {community_messages().text("tui.fingerprint.read_only_snapshot_tab_connection_before_after_esc_packets")};

        return page;
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused && !archive && !comparison;
    page.stacked = columns < 110;
    page.title = community_messages().text("tui.fingerprint.server", {{"view_name", view_name()}, {"snapshot_label", snapshot_label()}});
    const auto recorded_connection = [this](uint64_t number) {
        const auto found = std::find(sessions.begin(), sessions.end(), number);

        return found == sessions.end() ? community_messages().text("tui.fingerprint.recorded_connection_2") : community_messages().text("tui.capturebrowser.recorded_connection", {{"sessions_begin", to_string(found - sessions.begin() + 1)}});
    };
    string source = community_messages().text("tui.fingerprint.all_retained_connections");

    if (session) {
        source = recorded_connection(session);
    }

    page.status.push_back(source + (sessions.size() > 1 ? community_messages().text("tui.fingerprint.tab_changes_source") : "") + (filter.empty() ? "" : community_messages().text("tui.fingerprint.filter", {{"filter", filter}})));

    if (comparison_evidence) {
        const auto& side = comparison_after ? comparison->after : comparison->before;
        page.status.back() = (comparison_after ? community_messages().text("tui.fingerprint.after_session_supporting_evidence_rows", {{"side_session", to_string(side.session)}}, evidence_rows.size()) : community_messages().text("tui.fingerprint.before_session_supporting_evidence_rows", {{"side_session", to_string(side.session)}}, evidence_rows.size()));
    }

    page.primary.title = view_name();

    if (view == View::Findings) {
        page.primary.title = group_scope ? group_label(group_scope->second) : category_name();
    }
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = selected;
    page.primary_columns = min(columns * 60 / 100, size_t{100});

    if (view == View::Findings) {
        const size_t field_width = min(size_t{24}, (page.stacked ? columns : page.primary_columns) / 3);
        page.primary.heading = tui_pad_columns(community_messages().text("tui.table.kind"), 9) + tui_pad_columns(community_messages().text("tui.table.source"), 9) + tui_pad_columns(community_messages().text("tui.table.finding"), field_width + 1) + community_messages().text("tui.table.value");

        for (const auto row : finding_rows) {
            const auto& finding = findings.findings[row];
            string kind = community_messages().text("tui.fingerprint.hint");
            TuiTone tone = TuiTone::Field;

            if (finding.kind == FingerprintFindingKind::Advertised) {
                kind = community_messages().text("tui.fingerprint.report");
                tone = TuiTone::Type;
            } else if (finding.kind == FingerprintFindingKind::Observed) {
                kind = community_messages().text("tui.fingerprint.observed");
                tone = TuiTone::Field;
            } else if (finding.kind == FingerprintFindingKind::Conflict) {
                kind = community_messages().text("tui.fingerprint.conflict");
                tone = TuiTone::Error;
            } else if (finding.kind == FingerprintFindingKind::Inferred) {
                tone = TuiTone::Modified;
            }
            string field = field_label(finding.key);

            if (finding.key == "command.root") {
                field = community_messages().text("tui.fingerprint.root_command");
            } else if (finding.key.starts_with("command.completion")) {
                field = community_messages().text("tui.fingerprint.completion");
            }

            const auto group = finding_groups.find(row);
            const bool grouped = group != finding_groups.end() && group->second.size() > 1;

            if (grouped) {
                field = group_label(finding.key);
            }

            const auto shown_field = terminal_text(field, field_width);
            const string summary = grouped ? community_messages().text("tui.fingerprint.values_enter_expands", {}, group->second.size()) : finding_summary(finding);
            ostringstream row_text;
            row_text << std::left << tui_pad_columns(kind, 9) << std::setw(9) << ("#" + to_string(finding.session)) << tui_pad_columns(shown_field, field_width + 1) << terminal_text(summary, 512);
            string label = row_text.str();
            page.primary.lines.push_back(std::move(label));
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), tone}});
        }
    } else {
        for (const auto row : evidence_rows) {
            const auto& evidence = evidence_snapshot().entries[row];
            page.primary.lines.push_back(field_label(fingerprint_signal_name(evidence.signal)) + ": " + (evidence.command_tree ? community_messages().text("tui.fingerprint.reported_commands", {}, evidence.command_tree->roots.size()) : evidence.value) + (!session && sessions.size() > 1 ? " | " + recorded_connection(evidence.first.session) : ""));
        }
    }

    if (page.primary.lines.empty()) {
        page.primary.selectable = false;
        page.primary.lines = {view == View::Findings ? community_messages().text("tui.fingerprint.no_matching_findings") : community_messages().text("tui.fingerprint.no_matching_evidence")};
    }

    page.secondary.title = view == View::Findings ? community_messages().text("tui.fingerprint.finding_details") : community_messages().text("tui.fingerprint.evidence_details");
    page.secondary.lines = details();

    if (view != View::Findings || technical_details || (!selected_finding() && (archive || !access.target.empty()))) {
        page.secondary.lines.push_back(source_label());
    }

    page.secondary.offset = detail_offset;
    const auto& stats = evidence_snapshot().stats;
    const bool partial = findings.omitted_evidence ||
        findings.omitted_findings ||
        stats.evicted_evidence ||
        stats.skipped_packets ||
        stats.malformed_packets ||
        stats.rejected_signals;

    if (!technical_details && view == View::Findings && partial) {
        page.secondary.lines.push_back(community_messages().text("tui.fingerprint.coverage_partial_m_diagnostics"));
    }

    if (technical_details || view != View::Findings) {
        page.secondary.lines.push_back("");
        const auto coverage_key = partial ? "tui.fingerprint.partial_evidence_coverage_collector_totals_all_sessions_rows_evicted" : "tui.fingerprint.retained_evidence_collector_totals_all_sessions_rows_evicted_skipped";
        page.secondary.lines.push_back(community_messages().text(coverage_key, {
            {"stats_evidence", to_string(stats.evidence)},
            {"stats_evicted_evidence", to_string(stats.evicted_evidence)},
            {"stats_skipped_packets", to_string(stats.skipped_packets)},
            {"stats_malformed_packets", to_string(stats.malformed_packets)},
            {"stats_rejected_signals", to_string(stats.rejected_signals)}
        }));

        if (findings.omitted_evidence || findings.omitted_findings) {
            page.secondary.lines.push_back(community_messages().text("tui.fingerprint.analysis_omitted_evidence_rows_findings_missing_results_do_not", {{"findings_omitted_evidence", to_string(findings.omitted_evidence)}, {"findings_omitted_findings", to_string(findings.omitted_findings)}}));
        }
    }

    if (view == View::Packet) {
        page.primary = page.secondary;
        page.secondary = {};
    }

    render_footer(page, columns);
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

TuiPage TuiFingerprint::render_comparison(size_t rows, size_t columns) {
    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused && !archive && !comparison;
    page.stacked = columns < 110;
    page.title = community_messages().text("tui.fingerprint.server_comparison_read_only_snapshots");
    page.status.push_back((comparison_after ? community_messages().text("tui.fingerprint.before_session_after_session_enter_inspects_after_evidence", {{"before_session", to_string(comparison->before.session)}, {"after_session", to_string(comparison->after.session)}}) : community_messages().text("tui.fingerprint.before_session_after_session_enter_inspects_before_evidence", {{"before_session", to_string(comparison->before.session)}, {"after_session", to_string(comparison->after.session)}})));
    page.status.push_back(community_messages().text("tui.fingerprint.before_target_after_target", {{"before_target", escaped_value(comparison->before.target)}, {"after_target", escaped_value(comparison->after.target)}}));
    page.status.push_back(community_messages().text("tui.fingerprint.not_observed_means_absent_from_this_retained_sample_it"));
    page.primary.title = community_messages().text("tui.fingerprint.finding_changes");
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = comparison_selected;
    page.primary_columns = min(columns * 60 / 100, size_t{100});

    for (const auto& change : comparison->changes) {
        page.primary.lines.push_back(string(fingerprint_change_name(change.change)) + " | " + field_label(change.key) + " | " + kind_label(change.kind));
    }

    page.secondary.title = community_messages().text("tui.fingerprint.before_and_after_evidence");

    if (comparison->changes.empty()) {
        page.primary.selectable = false;
        page.primary.lines = {community_messages().text("tui.fingerprint.no_retained_finding_groups")};
        page.secondary.lines = {community_messages().text("tui.fingerprint.no_retained_finding_groups_on_either_side")};
    } else {
        page.secondary.lines = lines(describe_fingerprint_change(*comparison, comparison->changes[comparison_selected]));
    }

    page.secondary.offset = detail_offset;
    const auto& before = comparison->before.snapshot.stats;
    const auto& after = comparison->after.snapshot.stats;
    page.secondary.lines.push_back(community_messages().text("tui.fingerprint.collector_totals_before_after_evicted_skipped_malformed_rejected", {{"before_evicted_evidence", to_string(before.evicted_evidence)}, {"after_evicted_evidence", to_string(after.evicted_evidence)}, {"before_skipped_packets", to_string(before.skipped_packets)}, {"after_skipped_packets", to_string(after.skipped_packets)}, {"before_malformed_packets", to_string(before.malformed_packets)}, {"after_malformed_packets", to_string(after.malformed_packets)}, {"before_rejected_signals", to_string(before.rejected_signals)}, {"after_rejected_signals", to_string(after.rejected_signals)}}));

    if (comparison->before.target != comparison->after.target) {
        page.secondary.lines.push_back(community_messages().text("tui.fingerprint.targets_differ_differences_do_not_establish_a_change_to"));
    } else {
        page.secondary.lines.push_back(community_messages().text("tui.fingerprint.sessions_remain_separate_ids_observation_counts_and_timestamps_are"));
    }

    page.message = message;
    page.shortcuts = {community_messages().text("tui.fingerprint.j_k_arrows_pgup_dn_details_tab_before_after")};
    page.actions = {
        {community_messages().text("tui.fingerprint.enter_evidence"), '\r', !comparison->changes.empty()},
        {community_messages().text("tui.campaigns.u_inspect_bytes"), 'u', !comparison->changes.empty()},
        {community_messages().text("tui.fingerprint.b_findings"), 'b'}
    };
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

void TuiFingerprint::render_footer(TuiPage& page, size_t width) const {
    page.message = message;
    page.shortcuts = {community_messages().text("tui.entities.arrows_select_details_esc_back", {{"details_keys", "{ }"}})};
    page.actions = {
        {selected_group() ? community_messages().text("tui.fingerprint.enter_expand_group") : community_messages().text("tui.fingerprint.enter_evidence"), '\r', selected_finding() != nullptr},
        {community_messages().text("tui.fingerprint.e_all_evidence"), 'e'},
        {community_messages().text("tui.terminallog.filter_2"), '/'},
        {community_messages().text("tui.terminallog.x_clear_filter"), 'x', !filter.empty()},
        {community_messages().text("tui.fingerprint.s_export"), 's'},
        {community_messages().text("tui.fingerprint.o_open_saved"), 'o'},
        {community_messages().text("tui.byteinspector.c_compare"), 'c'},
        {community_messages().text("tui.fingerprint.l_live"), 'l'}
    };

    if (view == View::Packet) {
        page.actions = {{community_messages().text("tui.fingerprint.u_reply_bytes"), 'u'}, {community_messages().text("tui.fingerprint.r_request_bytes"), 'r'}, {community_messages().text("tui.fingerprint.b_evidence"), 'b'}, {community_messages().text("tui.fingerprint.l_live"), 'l'}};
    } else if (view == View::Evidence) {
        page.actions = {
            {community_messages().text("tui.fingerprint.enter_original_reply"), '\r', selected_evidence() != nullptr},
            {community_messages().text("tui.fingerprint.u_reply_bytes"), 'u', selected_evidence() != nullptr},
            {community_messages().text("tui.fingerprint.r_request_bytes"), 'r', selected_evidence() != nullptr},
            {community_messages().text("tui.fingerprint.b_findings"), 'b'},
            {community_messages().text("tui.terminallog.filter_2"), '/'},
            {community_messages().text("tui.terminallog.x_clear_filter"), 'x', !filter.empty()},
            {community_messages().text("tui.fingerprint.s_export"), 's'},
            {community_messages().text("tui.fingerprint.o_open_saved"), 'o'},
            {community_messages().text("tui.fingerprint.l_live"), 'l'}
        };
    }

    if (!comparison_evidence && !comparing) {
        page.actions.push_back({community_messages().text("tui.campaigns.y_copy_details"), 'y', selected_finding() || selected_evidence()});

        if (group_scope && view == View::Findings) {
            page.actions.push_back({community_messages().text("tui.fingerprint.b_all_findings"), 'b'});
        }
    }

    if (comparison_evidence) {
        page.actions = {{community_messages().text("tui.fingerprint.enter_packet"), '\r'}, {community_messages().text("tui.fingerprint.u_reply"), 'u'}, {community_messages().text("tui.fingerprint.r_request"), 'r'}, {community_messages().text("tui.fingerprint.b_comparison"), 'b'}};
        page.shortcuts = {community_messages().text("tui.fingerprint.j_k_arrows_tab_before_after_b_previous_view")};
    }

    if (!input_active()) {
        if (view != View::Packet && !comparing && !comparison_evidence) {
            page.actions.push_back({technical_details ? community_messages().text("tui.fingerprint.m_summary") : community_messages().text("tui.entities.m_technical_details"), 'm'});
        }

        if (view != View::Packet && !comparison_evidence) {
            page.sections = {
                {community_messages().text("tui.fingerprint.1_all"), '1', true, category == Category::All},
                {community_messages().text("tui.fingerprint.2_observed"), '2', true, category == Category::Observed},
                {community_messages().text("tui.fingerprint.3_server_reports"), '3', true, category == Category::Claims},
                {community_messages().text("tui.fingerprint.4_unverified_hints"), '4', true, category == Category::Inferences},
                {community_messages().text("tui.fingerprint.5_conflicts"), '5', true, category == Category::Conflicts}
            };
        }

        if (!archive && !comparison_evidence && view != View::Packet) {
            page.actions.push_back({paused ? community_messages().text("tui.terminallog.space_resume_live") : community_messages().text("tui.terminallog.space_pause_view"), ' '});
        }

        std::erase_if(page.actions, [&](const TuiAction& action) {
            return !action.enabled || (action.key == 'l' && !archive && !paused && view == View::Findings);
        });
        return;
    }

    const string label = input_prompt() + ": ";
    const size_t available = width > tui_character_column(label, label.size()) ? width - tui_character_column(label, label.size()) : 0;
    page.prompt = label + tui_text_tail(input, available);
    page.shortcuts = {community_messages().text("tui.fingerprint.enter_apply_ctrl_u_clear_esc_cancel_file_paths")};
    page.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
}

vector<string> TuiFingerprint::details() const {
    if (view == View::Packet) {
        return packet_details;
    }

    if (view == View::Evidence) {
        const auto* evidence = selected_evidence();

        if (!evidence) {
            return {community_messages().text("tui.fingerprint.no_retained_evidence_matches_this_selection"), community_messages().text("tui.fingerprint.x_clears_the_filter_b_returns_to_findings")};
        }

        if (technical_details) {
            return evidence_lines(*evidence);
        }

        const auto& source = evidence->first;
        string phase = "Play";

        if (source.context.state == ProtocolState::Status) {
            phase = "Status";
        } else if (source.context.state == ProtocolState::Configuration) {
            phase = "Configuration";
        }

        vector<string> result{
            field_label(fingerprint_signal_name(evidence->signal)) + ": " + (evidence->command_tree ? community_messages().text("tui.fingerprint.reported_root_commands", {}, evidence->command_tree->roots.size()) : escaped_value(evidence->value)),
            community_messages().text("tui.fingerprint.original_received_server_packet_recorded_connection", {{"source_session", to_string(source.session)}}),
            community_messages().text("tui.fingerprint.phase_protocol", {{"phase", phase}, {"context_protocol_version", to_string(source.context.protocol_version)}}),
            community_messages().text("tui.fingerprint.first_seen", {{"source_timestamp_unix_us", tui_timestamp(source.timestamp_unix_us)}}),
            community_messages().text("tui.fingerprint.received_times_last_seen", {{"evidence_observations", to_string(evidence->observations)}, {"last_timestamp_unix_us", tui_timestamp(evidence->last.timestamp_unix_us)}})
        };

        if (source.play_sequence) {
            result.push_back(community_messages().text("tui.fingerprint.original_packet", {{"source_play_sequence", to_string(*source.play_sequence)}}));
        }

        result.push_back(community_messages().text("tui.fingerprint.payload_bytes_sample_from_the_first_observation", {{"sample_payload_count", to_string(evidence->sample.payload.size())}}));
        result.push_back(community_messages().text("tui.fingerprint.enter_opens_the_original_packet_m_shows_exact_provenance"));

        return result;
    }

    const auto* finding = selected_finding();

    if (!finding) {
        string empty_message = community_messages().text("tui.fingerprint.no_retained_findings_match_this_category_session_and_filter");

        if (archive) {
            empty_message = community_messages().text("tui.fingerprint.no_findings_match_in_this_saved_snapshot");
        } else if (!snapshot.enabled) {
            empty_message = community_messages().text("tui.fingerprint.fingerprint_collection_is_unavailable_start_with_tui_on_before");
        }

        if (!snapshot.enabled && !archive) {
            return {empty_message};
        }

        vector<string> result{empty_message};
        if (!filter.empty() || category != Category::All) {
            result.push_back(community_messages().text("tui.fingerprint.1_shows_all_categories_x_clears_the_text_filter"));
        }
        result.push_back(community_messages().text("tui.fingerprint.missing_evidence_does_not_prove_that_software_is_absent"));
        if (technical_details) {
            result.push_back(category_description());
        }
        return result;
    }

    if (const auto* group = selected_group()) {
        vector<string> result{
            community_messages().text("tui.fingerprint.values", {{"finding_key", group_label(finding->key)}, {"group_size", to_string(group->size())}}),
            community_messages().text("tui.fingerprint.classification", {{"finding_kind", kind_label(finding->kind)}}),
            community_messages().text("tui.fingerprint.recorded_connection_retained_source_connection_may_be_closed", {{"finding_session", to_string(finding->session)}}),
            community_messages().text("tui.fingerprint.enter_expands_this_group_select_a_value_to_inspect"),
            kind_description(finding->kind)
        };

        for (const auto index : *group) {
            const auto& member = findings.findings[index];
            result.push_back("  " + member.value);

            if (technical_details) {
                result.push_back("    " + member.reason);

                for (const auto id : member.evidence_ids) {
                    result.push_back(community_messages().text("tui.fingerprint.evidence", {{"id", to_string(id)}}));
                }
            }
        }

        return result;
    }

    vector<string> result{
        field_label(finding->key) + ": " + escaped_value(technical_details ? finding->value : finding_summary(*finding)),
        community_messages().text("tui.fingerprint.classification", {{"finding_kind", kind_label(finding->kind)}})
    };

    if (finding->confidence) {
        result.push_back((*finding->confidence == FingerprintConfidence::Medium ? community_messages().text("tui.fingerprint.hint_strength_moderate_stronger_hint_still_unverified") : community_messages().text("tui.fingerprint.hint_strength_weak_still_unverified")));
    }

    result.push_back(community_messages().text("tui.fingerprint.recorded_connection_supporting_evidence_rows", {{"finding_session", to_string(finding->session)}}, finding->evidence_ids.size()));

    if (!technical_details) {
        result.push_back(community_messages().text("tui.fingerprint.meaning", {{"finding_kind", kind_description(finding->kind)}}));

        return result;
    }

    result.push_back(community_messages().text("tui.fingerprint.reason", {{"finding_reason", finding->reason}}));
    result.push_back(community_messages().text("tui.fingerprint.meaning", {{"finding_kind", kind_description(finding->kind)}}));
    result.push_back(community_messages().text("tui.fingerprint.session_retained_source_connection_may_be_closed", {{"finding_session", to_string(finding->session)}}));

    if (finding->kind == FingerprintFindingKind::Inferred) {
        result.emplace_back(community_messages().text("tui.fingerprint.confidence_is_a_rule_based_hint_strength_not_a"));
    }

    result.push_back(community_messages().text("tui.fingerprint.key", {{"finding_key", finding->key}}));

    if (!finding->signature_matches.empty()) {
        result.push_back(community_messages().text("tui.fingerprint.signature_catalog", {{"findings_signature_catalog", findings.signature_catalog}}));
    }

    for (const auto& match : finding->signature_matches) {
        result.push_back(community_messages().text("tui.fingerprint.signature", {{"match_signature", match.signature}}));
        result.push_back(community_messages().text("tui.fingerprint.matched", {{"match_signal", match.signal}, {"match_value", escaped_value(match.value)}}));
        result.push_back(community_messages().text("tui.fingerprint.reference", {{"match_source", match.source}}));
    }

    string ids = community_messages().text("tui.fingerprint.evidence_ids");

    for (const auto id : finding->evidence_ids) {
        ids += (ids.back() == ' ' ? "" : ", ") + to_string(id);
    }

    result.push_back(std::move(ids));

    return result;
}

string TuiFingerprint::view_name() const {
    switch (view) {
        case View::Findings:
            return community_messages().text("tui.fingerprint.findings");
        case View::Evidence:
            return parent || comparison_evidence ? community_messages().text("tui.fingerprint.evidence_2") : community_messages().text("tui.fingerprint.all_evidence");
        case View::Packet:
            return community_messages().text("tui.fingerprint.original_reply");
    }

    return {};
}

string TuiFingerprint::snapshot_label() const {
    if (comparison_evidence) {
        return comparison_after ? community_messages().text("tui.fingerprint.after_snapshot") : community_messages().text("tui.fingerprint.before_snapshot");
    }

    if (archive) {
        return community_messages().text("tui.fingerprint.saved_snapshot");
    }

    return paused ? community_messages().text("tui.entities.paused_snapshot") : community_messages().text("tui.entities.live");
}

string TuiFingerprint::source_label() const {
    if (comparison_evidence) {
        return community_messages().text("tui.fingerprint.comparison_evidence_tab_switches_before_after", {{"comparison_selected_key", comparison->changes[comparison_selected].key}});
    }

    if (parent) {
        return community_messages().text("tui.fingerprint.supporting_evidence_for", {{"parent_key", field_label(parent->key)}, {"parent_value", escaped_value(parent->value)}});
    }

    if (view == View::Evidence) {
        return community_messages().text("tui.fingerprint.all_evidence_in_the_selected_session_and_text_filter");
    }

    if (archive) {
        return community_messages().text("tui.fingerprint.saved_target_saved_at_unix_us", {{"archive_target", escaped_value(archive->target)}, {"archive_saved_at_unix_us", to_string(archive->saved_at_unix_us)}});
    }

    return access.target.empty() ? community_messages().text("tui.fingerprint.retained_observations_include_closed_connections_they_do_not_select")
                                 : community_messages().text("tui.fingerprint.target_tab_chooses_retained_connection_observations", {{"access_target", escaped_value(access.target)}});
}

string TuiFingerprint::input_prompt() const {
    switch (input_purpose) {
        case Input::Filter:
            return community_messages().text("tui.fingerprint.filter_3");
        case Input::Export:
            return community_messages().text("tui.fingerprint.export_to_new_path");
        case Input::Open:
            return community_messages().text("tui.fingerprint.open_saved_path");
        case Input::BaselineSession:
            return community_messages().text("tui.fingerprint.baseline_session");
        default:
            return community_messages().text("tui.fingerprint.compare_with_baseline_path");
    }
}

string TuiFingerprint::category_name() const {
    switch (category) {
        case Category::All:
            return community_messages().text("tui.fingerprint.all_findings");
        case Category::Observed:
            return community_messages().text("tui.fingerprint.observed_traffic");
        case Category::Claims:
            return community_messages().text("tui.fingerprint.server_reports");
        case Category::Inferences:
            return community_messages().text("tui.fingerprint.unverified_hints");
        case Category::Conflicts:
            return community_messages().text("tui.fingerprint.conflicts");
    }

    return {};
}

string TuiFingerprint::category_description() const {
    switch (category) {
        case Category::All:
            return community_messages().text("tui.fingerprint.observed_traffic_server_claims_and_inferences_conflicts_shown_first");
        case Category::Observed:
            return community_messages().text("tui.fingerprint.received_traffic_channel_and_command_names_do_not_identify");
        case Category::Claims:
            return community_messages().text("tui.fingerprint.server_self_reports_values_may_be_customized_forwarded_or");
        case Category::Inferences:
            return community_messages().text("tui.fingerprint.unverified_candidates_weak_or_moderate_hint_strength_not_installation");
        case Category::Conflicts:
            return community_messages().text("tui.fingerprint.different_values_in_one_session_inspect_all_alternatives");
    }

    return {};
}

string TuiFingerprint::finding_summary(const FingerprintFinding& finding) const {
    if (finding.key == "command.tree") {
        for (const auto& evidence : snapshot.entries) {
            if (evidence.command_tree && std::ranges::find(finding.evidence_ids, evidence.id) != finding.evidence_ids.end()) {
                return community_messages().text("tui.fingerprint.reported_root_commands_nodes", {{"command_tree_nodes", to_string(evidence.command_tree->nodes)}}, evidence.command_tree->roots.size());
            }
        }

        return community_messages().text("tui.fingerprint.received_command_tree_inspect_original_evidence");
    }

    return finding.value;
}

string TuiFingerprint::copy_selection() const {
    if (const auto* evidence = selected_evidence()) {
        return describe_fingerprint_packet(*evidence);
    }

    const auto* finding = selected_finding();

    if (!finding) {
        return {};
    }

    vector<size_t> indices;

    if (const auto* group = selected_group()) {
        indices = *group;
    } else {
        indices.push_back(finding_rows[selected]);
    }

    string result;

    for (const auto index : indices) {
        const auto& item = findings.findings[index];
        result += community_messages().text("tui.fingerprint.session", {{"item_kind", kind_label(item.kind)}, {"item_session", to_string(item.session)}, {"item_key", item.key}, {"item_value", escaped_value(item.value)}});
        result += community_messages().text("tui.fingerprint.reason_evidence_ids", {{"item_reason", item.reason}});

        for (const auto id : item.evidence_ids) {
            result += " " + to_string(id);
        }

        result += '\n';
    }

    return result;
}

string TuiFingerprint::escaped_value(string_view value) {
    return json(value).dump(-1, ' ', true, json::error_handler_t::replace);
}

string TuiFingerprint::field_label(string_view key) {
    const array<pair<string_view, string>, 22> labels{{
        {"status.version.name", community_messages().text("tui.fingerprint.status_version_name")},
        {"status.version.protocol", community_messages().text("tui.fingerprint.status_protocol_number")},
        {"status.players.online", community_messages().text("tui.fingerprint.reported_players_online")},
        {"status.players.max", community_messages().text("tui.fingerprint.reported_player_limit")},
        {"status.enforcesSecureChat", community_messages().text("tui.fingerprint.secure_chat_policy")},
        {"custom_payload.channel", community_messages().text("tui.fingerprint.payload_channel")},
        {"minecraft:brand", community_messages().text("tui.fingerprint.server_brand")},
        {"minecraft:register.channel", community_messages().text("tui.fingerprint.registered_channel")},
        {"command.tree", community_messages().text("tui.fingerprint.command_tree")},
        {"command.suggestion", community_messages().text("tui.fingerprint.autocomplete_reply")},
        {"gameplay.system_message", community_messages().text("tui.fingerprint.system_message_text")},
        {"gameplay.menu_title", community_messages().text("tui.fingerprint.menu_title_text")},
        {"software.family", community_messages().text("tui.fingerprint.software_family")},
        {"minecraft.compatibility", community_messages().text("tui.fingerprint.minecraft_compatibility")},
        {"command.root", community_messages().text("tui.fingerprint.advertised_root_command")},
        {"command.namespace", community_messages().text("tui.fingerprint.command_namespace")},
        {"command.completion.root", community_messages().text("tui.fingerprint.suggested_root_command")},
        {"command.completion.argument", community_messages().text("tui.fingerprint.suggested_argument")},
        {"command.completion.namespace", community_messages().text("tui.fingerprint.suggested_namespace")},
        {"plugin.candidate", community_messages().text("tui.fingerprint.possible_plugin_family")},
        {"anticheat.candidate", community_messages().text("tui.fingerprint.possible_anti_cheat")},
        {"integration.candidate", community_messages().text("tui.fingerprint.possible_integration")}
    }};
    const auto found = std::ranges::find(labels, key, &pair<string_view, string>::first);

    return string(found == labels.end() ? key : found->second);
}

string TuiFingerprint::group_label(string_view key) {
    if (key == "command.root") {
        return community_messages().text("tui.fingerprint.reported_commands_2");
    }

    if (key == "command.namespace") {
        return community_messages().text("tui.fingerprint.command_namespaces");
    }

    if (key == "minecraft:register.channel") {
        return community_messages().text("tui.fingerprint.registered_channels");
    }

    if (key == "custom_payload.channel") {
        return community_messages().text("tui.fingerprint.payload_channels");
    }

    if (key.starts_with("command.completion") || key == "command.suggestion") {
        return community_messages().text("tui.fingerprint.command_suggestions");
    }

    return {};
}

string TuiFingerprint::kind_label(FingerprintFindingKind kind) {
    switch (kind) {
        case FingerprintFindingKind::Observed:
            return community_messages().text("tui.fingerprint.observed_traffic");
        case FingerprintFindingKind::Advertised:
            return community_messages().text("tui.fingerprint.server_reported_value");
        case FingerprintFindingKind::Inferred:
            return community_messages().text("tui.fingerprint.inference");
        case FingerprintFindingKind::Conflict:
            return community_messages().text("tui.fingerprint.conflicting_evidence");
    }

    return community_messages().text("tui.fingerprint.unknown_classification");
}

vector<string> TuiFingerprint::evidence_lines(const FingerprintEvidence& evidence) {
    auto result = lines(describe_fingerprint_packet(evidence));
    result[0] = community_messages().text("tui.fingerprint.evidence_source_connection_id_first_original_server_packet", {{"evidence_id", to_string(evidence.id)}, {"first_session", to_string(evidence.first.session)}});
    result[1] = community_messages().text("tui.fingerprint.received_times", {{"evidence_signal", field_label(fingerprint_signal_name(evidence.signal))}, {"evidence_value", escaped_value(evidence.value)}, {"evidence_observations", to_string(evidence.observations)}});

    return result;
}

}
