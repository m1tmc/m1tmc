// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiFingerprint.hpp"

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
using std::move;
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
            return "A value or pattern received in original server traffic; its meaning may be unknown.";
        case FingerprintFindingKind::Advertised:
            return "The server advertised this value; it may be customized, forwarded or spoofed.";
        case FingerprintFindingKind::Inferred:
            return "A candidate explanation of retained evidence; implementation and installation are unverified.";
        case FingerprintFindingKind::Conflict:
            return "Different values appeared in one source session; inspect the alternatives before drawing conclusions.";
    }

    return {};
}

vector<string> lines(string_view text) {
    vector<string> result;
    istringstream input{string(text)};

    for (string line; getline(input, line);) {
        result.push_back(move(line));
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

            page.status.front() = "Name: " + name + " | s2c | protocol " + to_string(pinned->first.context.protocol_version) + " | " +
                                  to_string(pinned->sample.payload.size()) + " payload bytes";
        }

        page.actions = {{"u Details", 'u'}, {"r Request bytes", 'r'}, {"b Back", 'b'}};
        page.shortcuts = {"Read-only snapshot | Tab connection/before-after | Esc packets"};

        return page;
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused && !archive && !comparison;
    page.stacked = columns < 110;
    page.title = "Server | " + view_name() + snapshot_label();
    const auto recorded_connection = [this](uint64_t number) {
        const auto found = std::find(sessions.begin(), sessions.end(), number);

        return found == sessions.end() ? string("Recorded connection") : "Recorded connection " + to_string(found - sessions.begin() + 1);
    };
    string source = "All retained connections";

    if (session) {
        source = recorded_connection(session);
    }

    page.status.push_back(source + (sessions.size() > 1 ? " | Tab changes source" : "") + (filter.empty() ? "" : " | Filter: " + filter));

    if (comparison_evidence) {
        const auto& side = comparison_after ? comparison->after : comparison->before;
        page.status.back() = string(comparison_after ? "After session " : "Before session ") + to_string(side.session) + " | " +
                             to_string(evidence_rows.size()) + " supporting evidence rows";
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
        const size_t field_width = columns < 110 ? 22 : 16;
        page.primary.heading = "KIND     SOURCE   FINDING" + string(field_width - 6, ' ') + "VALUE";

        for (const auto row : finding_rows) {
            const auto& finding = findings.findings[row];
            string kind = "Hint~";
            TuiTone tone = TuiTone::Field;

            if (finding.kind == FingerprintFindingKind::Advertised) {
                kind = "Report";
                tone = TuiTone::Type;
            } else if (finding.kind == FingerprintFindingKind::Observed) {
                kind = "Observed";
                tone = TuiTone::Field;
            } else if (finding.kind == FingerprintFindingKind::Conflict) {
                kind = "Conflict";
                tone = TuiTone::Error;
            } else if (finding.kind == FingerprintFindingKind::Inferred) {
                tone = TuiTone::Modified;
            }
            string field = field_label(finding.key);

            if (finding.key == "command.root") {
                field = "Root command";
            } else if (finding.key.starts_with("command.completion")) {
                field = "Completion";
            }

            const auto group = finding_groups.find(row);
            const bool grouped = group != finding_groups.end() && group->second.size() > 1;

            if (grouped) {
                field = group_label(finding.key);
            }

            const auto shown_field = terminal_text(field, field_width);
            const string summary = grouped ? "> " + to_string(group->second.size()) + " values | Enter expands" : finding_summary(finding);
            ostringstream row_text;
            row_text << std::left << std::setw(9) << kind << std::setw(9) << ("#" + to_string(finding.session)) << std::setw(static_cast<int>(field_width + 1)) << shown_field << terminal_text(summary, 512);
            string label = row_text.str();
            page.primary.lines.push_back(move(label));
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), tone}});
        }
    } else {
        for (const auto row : evidence_rows) {
            const auto& evidence = evidence_snapshot().entries[row];
            page.primary.lines.push_back(field_label(fingerprint_signal_name(evidence.signal)) + ": " + (evidence.command_tree ? to_string(evidence.command_tree->roots.size()) + " reported commands" : evidence.value) + (!session && sessions.size() > 1 ? " | " + recorded_connection(evidence.first.session) : ""));
        }
    }

    if (page.primary.lines.empty()) {
        page.primary.selectable = false;
        page.primary.lines = {view == View::Findings ? "No matching findings." : "No matching evidence."};
    }

    page.secondary.title = view == View::Findings ? "Finding details" : "Evidence details";
    page.secondary.lines = details();

    if (view != View::Findings || technical_details || !selected_finding()) {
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
        page.secondary.lines.push_back("Coverage: partial | m diagnostics");
    }

    if (technical_details || view != View::Findings) {
        page.secondary.lines.push_back("");
        page.secondary.lines.push_back(string(partial ? "Partial evidence coverage" : "Retained evidence") + " | collector totals (all sessions): " + to_string(stats.evidence) + " rows, " + to_string(stats.evicted_evidence) + " evicted, " + to_string(stats.skipped_packets) + " skipped, " + to_string(stats.malformed_packets) + " malformed, " + to_string(stats.rejected_signals) + " rejected");

        if (findings.omitted_evidence || findings.omitted_findings) {
            page.secondary.lines.push_back("Analysis omitted: " + to_string(findings.omitted_evidence) + " evidence rows, " + to_string(findings.omitted_findings) + " findings. Missing results do not prove absence.");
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
    page.title = "Server | comparison | read-only snapshots";
    page.status.push_back("Before session " + to_string(comparison->before.session) + " -> after session " + to_string(comparison->after.session) + " | Enter inspects " + (comparison_after ? "AFTER" : "BEFORE") + " evidence");
    page.status.push_back("Before target: " + escaped_value(comparison->before.target) + " | After target: " + escaped_value(comparison->after.target));
    page.status.push_back("Not observed means absent from this retained sample; it does not prove removal.");
    page.primary.title = "Finding changes";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = comparison_selected;
    page.primary_columns = min(columns * 60 / 100, size_t{100});

    for (const auto& change : comparison->changes) {
        page.primary.lines.push_back(string(fingerprint_change_name(change.change)) + " | " + field_label(change.key) + " | " + kind_label(change.kind));
    }

    page.secondary.title = "Before and after evidence";

    if (comparison->changes.empty()) {
        page.primary.selectable = false;
        page.primary.lines = {"No retained finding groups."};
        page.secondary.lines = {"No retained finding groups on either side."};
    } else {
        page.secondary.lines = lines(describe_fingerprint_change(*comparison, comparison->changes[comparison_selected]));
    }

    page.secondary.offset = detail_offset;
    const auto& before = comparison->before.snapshot.stats;
    const auto& after = comparison->after.snapshot.stats;
    page.secondary.lines.push_back("Collector totals before/after: evicted " + to_string(before.evicted_evidence) + '/' + to_string(after.evicted_evidence) + " | skipped " + to_string(before.skipped_packets) + '/' + to_string(after.skipped_packets) + " | malformed " + to_string(before.malformed_packets) + '/' + to_string(after.malformed_packets) + " | rejected " + to_string(before.rejected_signals) + '/' + to_string(after.rejected_signals));

    if (comparison->before.target != comparison->after.target) {
        page.secondary.lines.push_back("Targets differ; differences do not establish a change to the same server.");
    } else {
        page.secondary.lines.push_back("Sessions remain separate; IDs, observation counts and timestamps are not semantic changes.");
    }

    page.message = message;
    page.shortcuts = {"j/k arrows | PgUp/Dn | [ ] details | Tab/< > before-after | Esc packets"};
    page.actions = {
        {"Enter Evidence", '\r', !comparison->changes.empty()},
        {"u Inspect bytes", 'u', !comparison->changes.empty()},
        {"b Findings", 'b'}
    };
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

void TuiFingerprint::render_footer(TuiPage& page, size_t width) const {
    page.message = message;
    page.shortcuts = {"Arrows select | { } details | Esc back"};
    page.actions = {
        {selected_group() ? "Enter Expand group" : "Enter Evidence", '\r', selected_finding() != nullptr},
        {"e All evidence", 'e'},
        {"/ Filter", '/'},
        {"x Clear filter", 'x', !filter.empty()},
        {"s Export", 's'},
        {"o Open saved", 'o'},
        {"c Compare", 'c'},
        {"l Live", 'l'}
    };

    if (view == View::Packet) {
        page.actions = {{"u Reply bytes", 'u'}, {"r Request bytes", 'r'}, {"b Evidence", 'b'}, {"l Live", 'l'}};
    } else if (view == View::Evidence) {
        page.actions = {
            {"Enter Original reply", '\r', selected_evidence() != nullptr},
            {"u Reply bytes", 'u', selected_evidence() != nullptr},
            {"r Request bytes", 'r', selected_evidence() != nullptr},
            {"b Findings", 'b'},
            {"/ Filter", '/'},
            {"x Clear filter", 'x', !filter.empty()},
            {"s Export", 's'},
            {"o Open saved", 'o'},
            {"l Live", 'l'}
        };
    }

    if (!comparison_evidence && !comparing) {
        page.actions.push_back({"y Copy details", 'y', selected_finding() || selected_evidence()});

        if (group_scope && view == View::Findings) {
            page.actions.push_back({"b All findings", 'b'});
        }
    }

    if (comparison_evidence) {
        page.actions = {{"Enter Packet", '\r'}, {"u Reply", 'u'}, {"r Request", 'r'}, {"b Comparison", 'b'}};
        page.shortcuts = {"j/k arrows | Tab before/after | b previous view | Esc packets"};
    }

    if (!input_active()) {
        if (view != View::Packet && !comparing && !comparison_evidence) {
            page.actions.push_back({technical_details ? "m Summary" : "m Technical details", 'm'});
        }

        if (view != View::Packet && !comparison_evidence) {
            page.sections = {
                {"1 All", '1', true, category == Category::All},
                {"2 Observed", '2', true, category == Category::Observed},
                {"3 Server reports", '3', true, category == Category::Claims},
                {"4 Unverified hints", '4', true, category == Category::Inferences},
                {"5 Conflicts", '5', true, category == Category::Conflicts}
            };
        }

        if (!archive && !comparison_evidence && view != View::Packet) {
            page.actions.push_back({paused ? "Space Resume live" : "Space Pause view", ' '});
        }

        return;
    }

    const string label = input_prompt() + ": ";
    const size_t available = width > label.size() ? width - label.size() : 0;
    page.prompt = label + tui_text_tail(input, available);
    page.shortcuts = {"Enter apply | Ctrl+U clear | Esc cancel | File paths accept spaces"};
    page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
}

vector<string> TuiFingerprint::details() const {
    if (view == View::Packet) {
        return packet_details;
    }

    if (view == View::Evidence) {
        const auto* evidence = selected_evidence();

        if (!evidence) {
            return {"No retained evidence matches this selection.", "x clears the filter; b returns to findings."};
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
            field_label(fingerprint_signal_name(evidence->signal)) + ": " + (evidence->command_tree ? to_string(evidence->command_tree->roots.size()) + " reported root commands" : escaped_value(evidence->value)),
            "Original received server packet | recorded connection " + to_string(source.session),
            "Phase: " + phase + " | protocol " + to_string(source.context.protocol_version),
            "First seen: " + tui_timestamp(source.timestamp_unix_us),
            "Received " + to_string(evidence->observations) + " times | last seen: " + tui_timestamp(evidence->last.timestamp_unix_us)
        };

        if (source.play_sequence) {
            result.push_back("Original packet: #" + to_string(*source.play_sequence));
        }

        result.push_back("Payload: " + to_string(evidence->sample.payload.size()) + " bytes | sample from the first observation");
        result.push_back("Enter opens the original packet; m shows exact provenance.");

        return result;
    }

    const auto* finding = selected_finding();

    if (!finding) {
        string empty_message = "No retained findings match this category, session and filter.";

        if (archive) {
            empty_message = "No findings match in this saved snapshot.";
        } else if (!snapshot.enabled) {
            empty_message = "Fingerprint collection is unavailable. Start with --tui on before connecting.";
        }

        return {move(empty_message), category_description(), "1 shows all categories; x clears the text filter; e opens all evidence.",
                "Missing evidence does not prove that software is absent. A server-list ping through this proxy supplies Status evidence.",
                "This view is passive; it sends no probes."};
    }

    if (const auto* group = selected_group()) {
        vector<string> result{
            group_label(finding->key) + ": " + to_string(group->size()) + " values",
            "Classification: " + kind_label(finding->kind),
            "Recorded connection: " + to_string(finding->session) + " (retained source connection; may be closed)",
            "Enter expands this group; select a value to inspect its original evidence.",
            kind_description(finding->kind)
        };

        for (const auto index : *group) {
            const auto& member = findings.findings[index];
            result.push_back("  " + member.value);

            if (technical_details) {
                result.push_back("    " + member.reason);

                for (const auto id : member.evidence_ids) {
                    result.push_back("    Evidence #" + to_string(id));
                }
            }
        }

        return result;
    }

    vector<string> result{
        field_label(finding->key) + ": " + escaped_value(technical_details ? finding->value : finding_summary(*finding)),
        "Classification: " + kind_label(finding->kind)
    };

    if (finding->confidence) {
        result.push_back(string("Hint strength: ") +
                         (*finding->confidence == FingerprintConfidence::Medium ? "Moderate (stronger hint; still unverified)" : "Weak (still unverified)"));
    }

    result.push_back("Recorded connection: " + to_string(finding->session) + " | " + to_string(finding->evidence_ids.size()) + " supporting evidence rows");

    if (!technical_details) {
        result.push_back("Meaning: " + kind_description(finding->kind));

        return result;
    }

    result.push_back("Reason: " + finding->reason);
    result.push_back("Meaning: " + kind_description(finding->kind));
    result.push_back("Session: " + to_string(finding->session) + " (retained source connection; may be closed)");

    if (finding->kind == FingerprintFindingKind::Inferred) {
        result.emplace_back("Confidence is a rule-based hint strength, not a measured probability. Repeated packets do not raise it.");
    }

    result.push_back("Key: " + finding->key);

    if (!finding->signature_matches.empty()) {
        result.push_back("Signature catalog: " + findings.signature_catalog);
    }

    for (const auto& match : finding->signature_matches) {
        result.push_back("Signature: " + match.signature);
        result.push_back("Matched: " + match.signal + "=" + escaped_value(match.value));
        result.push_back("Reference: " + match.source);
    }

    string ids = "Evidence IDs: ";

    for (const auto id : finding->evidence_ids) {
        ids += (ids.back() == ' ' ? "" : ", ") + to_string(id);
    }

    result.push_back(move(ids));

    return result;
}

string TuiFingerprint::view_name() const {
    switch (view) {
        case View::Findings:
            return "Findings";
        case View::Evidence:
            return parent || comparison_evidence ? "Evidence" : "All evidence";
        case View::Packet:
            return "Original reply";
    }

    return {};
}

string TuiFingerprint::snapshot_label() const {
    if (comparison_evidence) {
        return comparison_after ? " | after snapshot" : " | before snapshot";
    }

    if (archive) {
        return " | saved snapshot";
    }

    return paused ? " | paused snapshot" : " | live";
}

string TuiFingerprint::source_label() const {
    if (comparison_evidence) {
        return "Comparison evidence | " + comparison->changes[comparison_selected].key + " | Tab switches before/after";
    }

    if (parent) {
        return "Supporting evidence for " + field_label(parent->key) + "=" + escaped_value(parent->value);
    }

    if (view == View::Evidence) {
        return "All evidence in the selected session and text filter; category selection applies only to findings.";
    }

    if (archive) {
        return "Saved target: " + escaped_value(archive->target) + " | saved_at_unix_us=" + to_string(archive->saved_at_unix_us);
    }

    return access.target.empty() ? "Retained observations include closed connections; they do not select a live execution target."
                                 : "Target: " + escaped_value(access.target) + " | Tab chooses retained connection observations.";
}

string TuiFingerprint::input_prompt() const {
    switch (input_purpose) {
        case Input::Filter:
            return "Filter";
        case Input::Export:
            return "Export to new path";
        case Input::Open:
            return "Open saved path";
        case Input::BaselineSession:
            return "Baseline session";
        default:
            return "Compare with baseline path";
    }
}

string TuiFingerprint::category_name() const {
    switch (category) {
        case Category::All:
            return "All findings";
        case Category::Observed:
            return "Observed traffic";
        case Category::Claims:
            return "Server reports";
        case Category::Inferences:
            return "Unverified hints";
        case Category::Conflicts:
            return "Conflicts";
    }

    return {};
}

string TuiFingerprint::category_description() const {
    switch (category) {
        case Category::All:
            return "Observed traffic, server claims and inferences | Conflicts shown first";
        case Category::Observed:
            return "Received traffic; channel and command names do not identify their owner.";
        case Category::Claims:
            return "Server self-reports; values may be customized, forwarded or spoofed.";
        case Category::Inferences:
            return "Unverified candidates | Weak or moderate hint strength; not installation verification";
        case Category::Conflicts:
            return "Different values in one session; inspect all alternatives.";
    }

    return {};
}

string TuiFingerprint::finding_summary(const FingerprintFinding& finding) const {
    if (finding.key == "command.tree") {
        for (const auto& evidence : snapshot.entries) {
            if (evidence.command_tree && std::ranges::find(finding.evidence_ids, evidence.id) != finding.evidence_ids.end()) {
                return to_string(evidence.command_tree->roots.size()) + " reported root commands | " + to_string(evidence.command_tree->nodes) + " nodes";
            }
        }

        return "Received command tree | inspect original evidence";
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
        result += kind_label(item.kind) + " | session=" + to_string(item.session) + " | " + item.key + "=" + escaped_value(item.value) + "\n";
        result += "Reason: " + item.reason + "\nEvidence IDs:";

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
    constexpr array<pair<string_view, string_view>, 22> labels{{
        {"status.version.name", "Status version name"},
        {"status.version.protocol", "Status protocol number"},
        {"status.players.online", "Reported players online"},
        {"status.players.max", "Reported player limit"},
        {"status.enforcesSecureChat", "Secure-chat policy"},
        {"custom_payload.channel", "Payload channel"},
        {"minecraft:brand", "Server brand"},
        {"minecraft:register.channel", "Registered channel"},
        {"command.tree", "Command tree"},
        {"command.suggestion", "Autocomplete reply"},
        {"gameplay.system_message", "System-message text"},
        {"gameplay.menu_title", "Menu-title text"},
        {"software.family", "Software family"},
        {"minecraft.compatibility", "Minecraft compatibility"},
        {"command.root", "Advertised root command"},
        {"command.namespace", "Command namespace"},
        {"command.completion.root", "Suggested root command"},
        {"command.completion.argument", "Suggested argument"},
        {"command.completion.namespace", "Suggested namespace"},
        {"plugin.candidate", "Possible plugin family"},
        {"anticheat.candidate", "Possible anti-cheat"},
        {"integration.candidate", "Possible integration"}
    }};
    const auto found = std::ranges::find(labels, key, &pair<string_view, string_view>::first);

    return string(found == labels.end() ? key : found->second);
}

string TuiFingerprint::group_label(string_view key) {
    if (key == "command.root") {
        return "Reported commands";
    }

    if (key == "command.namespace") {
        return "Command namespaces";
    }

    if (key == "minecraft:register.channel") {
        return "Registered channels";
    }

    if (key == "custom_payload.channel") {
        return "Payload channels";
    }

    if (key.starts_with("command.completion") || key == "command.suggestion") {
        return "Command suggestions";
    }

    return {};
}

string TuiFingerprint::kind_label(FingerprintFindingKind kind) {
    switch (kind) {
        case FingerprintFindingKind::Observed:
            return "Observed traffic";
        case FingerprintFindingKind::Advertised:
            return "Server-reported value";
        case FingerprintFindingKind::Inferred:
            return "Inference";
        case FingerprintFindingKind::Conflict:
            return "Conflicting evidence";
    }

    return "Unknown classification";
}

vector<string> TuiFingerprint::evidence_lines(const FingerprintEvidence& evidence) {
    auto result = lines(describe_fingerprint_packet(evidence));
    result[0] = "Evidence #" + to_string(evidence.id) + " | Source connection ID: " + to_string(evidence.first.session) + " | first original server packet";
    result[1] = field_label(fingerprint_signal_name(evidence.signal)) + ": " + escaped_value(evidence.value) + " | Received " + to_string(evidence.observations) + " times";

    return result;
}

}
