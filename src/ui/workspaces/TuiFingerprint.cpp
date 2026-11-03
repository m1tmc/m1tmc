// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiFingerprint.hpp"

#include "control/FingerprintInspection.hpp"
#include "research/FingerprintContext.hpp"
#include "research/CommandEvidence.hpp"
#include "ui/components/TuiLayout.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <set>
#include <sstream>
#include <iomanip>
#include <tuple>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::clamp;
using std::getline;
using std::istringstream;
using std::min;
using std::move;
using std::optional;
using std::ostringstream;
using std::pair;
using std::set;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_DISPLAYED_EVIDENCE = 128;
constexpr size_t MAXIMUM_EVIDENCE_INSPECTION_BYTES = 128 * 1024;
constexpr size_t MAXIMUM_FINGERPRINT_DETAIL_LINES = 8192;
constexpr size_t MAXIMUM_FILTER_CHARACTERS = 128;
constexpr size_t MAXIMUM_ARCHIVE_PATH_CHARACTERS = 1024;

size_t shifted(size_t index, int offset, size_t count) {
    if (count == 0) {
        return 0;
    }
    return static_cast<size_t>(clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(count - 1)));
}

string folded(string_view value) {
    string result(value);
    for (char& character : result) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
    return result;
}

string escaped_value(string_view value) {
    return json(value).dump(-1, ' ', true, json::error_handler_t::replace);
}

bool same_finding(const FingerprintFinding& left, const FingerprintFinding& right) {
    return left.session == right.session && left.kind == right.kind && left.key == right.key && left.value == right.value;
}

int finding_order(FingerprintFindingKind kind) {
    if (kind == FingerprintFindingKind::Conflict) {
        return 0;
    }
    if (kind == FingerprintFindingKind::Observed) {
        return 1;
    }
    return kind == FingerprintFindingKind::Advertised ? 2 : 3;
}

string field_label(string_view key) {
    constexpr array<pair<string_view, string_view>, 22> labels{{
        {"status.version.name", "Status version name"},
        {"status.version.protocol", "Status protocol number"}, {"status.players.online", "Reported players online"}, {"status.players.max", "Reported player limit"}, {"status.enforcesSecureChat", "Secure-chat policy"},
        {"custom_payload.channel", "Payload channel"}, {"minecraft:brand", "Server brand"}, {"minecraft:register.channel", "Registered channel"},
        {"command.tree", "Command tree"}, {"command.suggestion", "Autocomplete reply"}, {"gameplay.system_message", "System-message text"},
        {"gameplay.menu_title", "Menu-title text"}, {"software.family", "Software family"}, {"minecraft.compatibility", "Minecraft compatibility"},
        {"command.root", "Advertised root command"}, {"command.namespace", "Command namespace"}, {"command.completion.root", "Suggested root command"},
        {"command.completion.argument", "Suggested argument"}, {"command.completion.namespace", "Suggested namespace"},
        {"plugin.candidate", "Possible plugin family"}, {"anticheat.candidate", "Possible anti-cheat"}, {"integration.candidate", "Possible integration"}}};
    const auto found = std::ranges::find(labels, key, &pair<string_view, string_view>::first);
    return string(found == labels.end() ? key : found->second);
}

string group_label(string_view key) {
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

string kind_label(FingerprintFindingKind kind) {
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

vector<string> evidence_lines(const FingerprintEvidence& evidence) {
    auto result = lines(describe_fingerprint_packet(evidence));
    result[0] = "Evidence #" + to_string(evidence.id) + " | Source connection ID: " + to_string(evidence.first.session) + " | first original server packet";
    result[1] = field_label(fingerprint_signal_name(evidence.signal)) + ": " + escaped_value(evidence.value) + " | Received " + to_string(evidence.observations) + " times";
    return result;
}

}

TuiFingerprint::TuiFingerprint(FingerprintWorkspaceAccess access) : access(move(access)) {
}

void TuiFingerprint::open() {
    close();
    visible = true;
    reload();
}

void TuiFingerprint::clear_packet() {
    inspector.close();
    pinned.reset();
    packet_details.clear();
}

void TuiFingerprint::close() {
    visible = false;
    paused = false;
    technical_details = false;
    clear_packet();
    cancel_input();
    snapshot = {};
    findings = {};
    archive.reset();
    comparison.reset();
    comparing = false;
    comparison_evidence = false;
    comparison_after = true;
    comparison_selected = 0;
    finding_rows.clear();
    finding_groups.clear();
    evidence_rows.clear();
    sessions.clear();
    parent.reset();
    session = 0;
    group_scope.reset();
    selected = 0;
    detail_offset = 0;
    view = View::Findings;
    category = Category::All;
    filter.clear();
    message.clear();
}

void TuiFingerprint::refresh() {
    if (visible && !paused && !input_active() && !archive && !comparison) {
        reload();
    }
}

const FingerprintFinding* TuiFingerprint::selected_finding() const {
    if (comparing || comparison_evidence) {
        return nullptr;
    }
    if (parent) {
        return &*parent;
    }
    return view == View::Findings && selected < finding_rows.size() ? &findings.findings[finding_rows[selected]] : nullptr;
}

const FingerprintEvidence* TuiFingerprint::selected_evidence() const {
    if (comparing) {
        return nullptr;
    }
    if (pinned) {
        return &*pinned;
    }
    return view != View::Findings && selected < evidence_rows.size() ? &evidence_snapshot().entries[evidence_rows[selected]] : nullptr;
}

const FingerprintSnapshot& TuiFingerprint::evidence_snapshot() const {
    if (!comparison_evidence || !comparison) {
        return snapshot;
    }
    const auto& side = comparison_after ? comparison->after : comparison->before;
    return side.snapshot;
}

bool TuiFingerprint::matches_category(FingerprintFindingKind kind) const {
    return category == Category::All || (category == Category::Observed && kind == FingerprintFindingKind::Observed) ||
        (category == Category::Claims && kind == FingerprintFindingKind::Advertised) ||
        (category == Category::Inferences && kind == FingerprintFindingKind::Inferred) ||
        (category == Category::Conflicts && kind == FingerprintFindingKind::Conflict);
}

void TuiFingerprint::select_category(Category next) {
    if (category == next && view == View::Findings && !group_scope) {
        return;
    }
    category = next;
    group_scope.reset();
    parent.reset();
    clear_packet();
    view = View::Findings;
    selected = 0;
    detail_offset = 0;
    rebuild();
    message.clear();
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

void TuiFingerprint::rebuild() {
    finding_rows.clear();
    finding_groups.clear();
    evidence_rows.clear();
    const auto query = folded(filter);
    set<uint64_t> supporting;
    for (size_t index = 0; index < findings.findings.size(); ++index) {
        const auto& finding = findings.findings[index];
        auto text = folded(finding.key + " " + field_label(finding.key) + " " + finding.value + " " + kind_label(finding.kind) + " " +
            string(fingerprint_finding_kind_name(finding.kind)) + " " + (finding.confidence ? string(fingerprint_confidence_name(*finding.confidence)) : ""));
        if (finding.confidence) {
            text += *finding.confidence == FingerprintConfidence::Medium ? " moderate hint" : " weak hint";
        }
        for (const auto& match : finding.signature_matches) {
            text += " " + folded(match.signature + " " + match.signal + " " + match.value);
        }
        if ((!session || finding.session == session) && (query.empty() || text.contains(query))) {
            supporting.insert(finding.evidence_ids.begin(), finding.evidence_ids.end());
            if (matches_category(finding.kind) && (!group_scope || (finding.session == group_scope->first && finding.key == group_scope->second))) {
                finding_rows.push_back(index);
            }
        }
    }
    std::stable_sort(finding_rows.begin(), finding_rows.end(),
        [&](size_t left, size_t right) {
            const auto& before = findings.findings[left];
            const auto& after = findings.findings[right];
            return std::tuple{finding_order(before.kind), before.session, before.key, before.value} <
                std::tuple{finding_order(after.kind), after.session, after.key, after.value};
        });
    if (query.empty() && !group_scope) {
        vector<size_t> grouped_rows;
        std::map<std::tuple<uint64_t, FingerprintFindingKind, string>, size_t> representatives;
        for (const auto index : finding_rows) {
            const auto& finding = findings.findings[index];
            if (group_label(finding.key).empty()) {
                grouped_rows.push_back(index);
                continue;
            }
            const auto [found, inserted] = representatives.emplace(std::tuple{finding.session, finding.kind, finding.key}, index);
            if (inserted) {
                grouped_rows.push_back(index);
            }
            finding_groups[found->second].push_back(index);
        }
        finding_rows = move(grouped_rows);
    }
    const auto& source = evidence_snapshot();
    for (size_t index = 0; index < min(source.entries.size(), MAXIMUM_DISPLAYED_EVIDENCE); ++index) {
        const auto& evidence = source.entries[index];
        if (comparison_evidence && comparison) {
            const auto& change = comparison->changes[comparison_selected];
            const auto& side = comparison_after ? change.after : change.before;
            if (std::ranges::none_of(
                    side, [&](const auto& finding) { return std::ranges::find(finding.evidence_ids, evidence.id) != finding.evidence_ids.end(); })) {
                continue;
            }
            evidence_rows.push_back(index);
            continue;
        }
        if (session && evidence.first.session != session) {
            continue;
        }
        if (parent) {
            if (evidence.first.session != parent->session || std::ranges::find(parent->evidence_ids, evidence.id) == parent->evidence_ids.end()) {
                continue;
            }
        } else if (!query.empty() && !supporting.contains(evidence.id)) {
            const auto key = fingerprint_signal_name(evidence.signal);
            auto text = folded(string(key) + " " + field_label(key) + " " + evidence.value);
            if (evidence.request) {
                const auto request = decode_completion_request(evidence.request->sample, evidence.request->source.context);
                if (request) {
                    text += " " + folded(request->input);
                }
            }
            if (!text.contains(query)) {
                continue;
            }
        }
        evidence_rows.push_back(index);
    }
    const size_t count = view == View::Findings ? finding_rows.size() : evidence_rows.size();
    selected = min(selected, count ? count - 1 : 0);
}

const vector<size_t>* TuiFingerprint::selected_group() const {
    if (view != View::Findings || selected >= finding_rows.size()) {
        return nullptr;
    }
    const auto found = finding_groups.find(finding_rows[selected]);
    return found != finding_groups.end() && found->second.size() > 1 ? &found->second : nullptr;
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

void TuiFingerprint::reload() {
    if (archive) {
        return;
    }
    const auto* old_finding = selected_finding();
    const bool was_group = selected_group() != nullptr;
    const auto previous = old_finding ? optional<FingerprintFinding>{*old_finding} : optional<FingerprintFinding>{};
    const auto* old_evidence = selected_evidence();
    const auto evidence_id = old_evidence ? old_evidence->id : 0;
    snapshot = access.snapshot ? access.snapshot() : FingerprintSnapshot{};
    findings = analyze_fingerprint(snapshot);
    sessions.clear();
    for (const auto& evidence : snapshot.entries) {
        if (evidence.first.session) {
            sessions.push_back(evidence.first.session);
        }
    }
    std::ranges::sort(sessions);
    const auto duplicates = std::ranges::unique(sessions);
    sessions.erase(duplicates.begin(), duplicates.end());
    if (parent) {
        const auto found = std::ranges::find_if(findings.findings, [&](const auto& finding) { return same_finding(finding, *parent); });
        if (found != findings.findings.end()) {
            parent = *found;
        } else {
            parent.reset();
            clear_packet();
            view = View::Findings;
            message = "Supporting evidence was evicted; showing retained findings.";
        }
    }
    rebuild();
    if (view == View::Findings && previous) {
        const auto found = std::ranges::find_if(finding_rows, [&](size_t index) {
            const auto& finding = findings.findings[index];
            return was_group ? finding.session == previous->session && finding.kind == previous->kind && finding.key == previous->key
                             : same_finding(finding, *previous);
        });
        if (found != finding_rows.end()) {
            selected = static_cast<size_t>(found - finding_rows.begin());
        }
    } else if (view == View::Evidence && evidence_id) {
        const auto found = std::ranges::find_if(evidence_rows, [&](size_t index) { return snapshot.entries[index].id == evidence_id; });
        if (found != evidence_rows.end()) {
            selected = static_cast<size_t>(found - evidence_rows.begin());
        } else {
            message = "Selected evidence was evicted; showing the retained evidence list.";
        }
    }
}

void TuiFingerprint::cycle_session() {
    const auto current = std::ranges::find(sessions, session);
    if (session == 0) {
        session = sessions.empty() ? 0 : sessions.front();
    } else if (current != sessions.end() && current + 1 != sessions.end()) {
        session = *(current + 1);
    } else {
        session = 0;
    }
    parent.reset();
    group_scope.reset();
    clear_packet();
    view = View::Findings;
    selected = 0;
    detail_offset = 0;
    rebuild();
    paused = true;
    message.clear();
}

void TuiFingerprint::open_evidence() {
    if (const auto* group = selected_group()) {
        const auto& finding = findings.findings[group->front()];
        group_scope = {finding.session, finding.key};
        selected = 0;
        detail_offset = 0;
        paused = true;
        rebuild();
        message.clear();
        return;
    }
    const auto* finding = selected_finding();
    if (!finding) {
        message = "Select a finding first.";
        return;
    }
    parent = *finding;
    view = View::Evidence;
    selected = 0;
    detail_offset = 0;
    rebuild();
    paused = true;
    message.clear();
}

void TuiFingerprint::open_packet(bool bytes) {
    const auto* evidence = selected_evidence();
    if (!evidence) {
        message = "Select retained evidence first; Enter opens a finding's evidence.";
        return;
    }
    if (!evidence->id || !evidence->first.session || evidence->first.context.direction != PacketDirection::ServerToClient ||
        evidence->first.packet_id != evidence->sample.identifier || evidence->first.session != evidence->last.session) {
        message = "Evidence provenance does not match an original server packet.";
        return;
    }
    if (evidence->sample.payload.size() > MAXIMUM_EVIDENCE_INSPECTION_BYTES) {
        message = "Packet exceeds the 128 KiB evidence inspection limit.";
        return;
    }
    if (!pinned) {
        pinned = *evidence;
        packet_details = evidence_lines(*pinned);
    }
    view = View::Packet;
    detail_offset = 0;
    paused = true;
    message.clear();
    if (bytes) {
        const PacketHistoryEntry packet{pinned->first.play_sequence.value_or(0), pinned->first.context, pinned->sample, false};
        if (!inspector.open(pinned->first.session, packet, "evidence " + to_string(pinned->id) + " original")) {
            message = "Byte inspection is limited to 64 KiB; the original evidence sample remains retained.";
        }
    } else {
        inspector.close();
    }
}

void TuiFingerprint::open_request() {
    const auto* evidence = selected_evidence();
    if (!evidence || !evidence->request || !completion_context(*evidence)) {
        message = "No validated autocomplete request is retained for this evidence.";
        return;
    }
    if (!pinned) {
        pinned = *evidence;
        packet_details = evidence_lines(*pinned);
    }
    const auto& request = *pinned->request;
    const PacketHistoryEntry packet{request.source.play_sequence.value_or(0), request.source.context, request.sample, false};
    if (inspector.open(request.source.session, packet, "evidence " + to_string(pinned->id) + " matched request")) {
        view = View::Packet;
        paused = true;
        detail_offset = 0;
        message.clear();
    } else {
        message = "Could not inspect the retained request.";
    }
}

bool TuiFingerprint::go_back() {
    if (!inspector.visible && view == View::Findings && !group_scope) {
        return false;
    }
    back();
    return true;
}

void TuiFingerprint::back() {
    if (inspector.visible) {
        inspector.close();
        return;
    }
    if (view == View::Findings && group_scope) {
        const auto previous = *group_scope;
        group_scope.reset();
        rebuild();
        const auto found = std::ranges::find_if(finding_rows, [&](size_t index) {
            return findings.findings[index].session == previous.first && findings.findings[index].key == previous.second;
        });
        selected = found == finding_rows.end() ? 0 : static_cast<size_t>(found - finding_rows.begin());
    } else if (view == View::Packet) {
        clear_packet();
        view = View::Evidence;
    } else if (view == View::Evidence) {
        if (comparison_evidence) {
            comparison_evidence = false;
            comparing = true;
            selected = 0;
            detail_offset = 0;
            message.clear();
            return;
        }
        const auto previous = parent;
        parent.reset();
        view = View::Findings;
        selected = 0;
        rebuild();
        if (previous) {
            const auto found = std::ranges::find_if(finding_rows, [&](size_t index) { return same_finding(findings.findings[index], *previous); });
            if (found != finding_rows.end()) {
                selected = static_cast<size_t>(found - finding_rows.begin());
            }
        }
    }
    detail_offset = 0;
    message.clear();
}

void TuiFingerprint::navigate(int offset) {
    if (input_active()) {
        return;
    }
    if (comparing && comparison) {
        comparison_selected = shifted(comparison_selected, offset, comparison->changes.size());
        detail_offset = 0;
        return;
    }
    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }
    if (view == View::Packet) {
        detail_offset = shifted(detail_offset, offset, MAXIMUM_FINGERPRINT_DETAIL_LINES);
    } else {
        selected = shifted(selected, offset, view == View::Findings ? finding_rows.size() : evidence_rows.size());
        detail_offset = 0;
    }
    paused = true;
}

bool TuiFingerprint::input_active() const {
    return input_purpose != Input::None;
}

void TuiFingerprint::cancel_input() {
    input_purpose = Input::None;
    input_overflow = false;
    text_input.reset();
    input.clear();
    pending_current.reset();
    pending_baseline.reset();
    message.clear();
}

void TuiFingerprint::paste_character(unsigned char value) {
    if (!input_active()) {
        return;
    }
    const size_t limit = input_purpose == Input::Filter ? MAXIMUM_FILTER_CHARACTERS : MAXIMUM_ARCHIVE_PATH_CHARACTERS;
    text_input.append(input, value, limit);
    if (text_input.failed()) {
        input_overflow = true;
        message = text_input.error();
    }
}

void TuiFingerprint::escape(string_view sequence) {
    if (input_active()) {
        return;
    }
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    } else if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        navigate(-TERMINAL_LIST_BOUNDARY_STEP);
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        navigate(TERMINAL_LIST_BOUNDARY_STEP);
    }
}

void TuiFingerprint::begin_file(Input purpose) {
    if (purpose != Input::Open) {
        auto current = make_fingerprint_archive(snapshot, session, archive ? archive->target : access.target);
        if (!current) {
            message = current.error();
            return;
        }
        if (purpose == Input::Compare && fingerprint_sessions(current->snapshot).size() > 1) {
            message = "Select one current session with Tab before comparing.";
            return;
        }
        if (purpose == Input::Compare && archive) {
            current->saved_at_unix_us = archive->saved_at_unix_us;
        }
        pending_current = move(*current);
    }
    input_purpose = purpose;
    input.clear();
    input_overflow = false;
    text_input.reset();
    paused = true;
    message.clear();
    if (purpose == Input::Export || purpose == Input::Compare) {
        message = "Uses all retained evidence in the session scope; view filters do not limit it.";
    }
}

void TuiFingerprint::export_snapshot() {
    const auto result = save_fingerprint_archive(input, *pending_current);
    if (!result) {
        message = result.error();
        return;
    }
    const auto count = pending_current->snapshot.entries.size();
    cancel_input();
    message = "Saved " + to_string(count) + " evidence rows, findings and original samples.";
}

void TuiFingerprint::select_baseline_session() {
    uint64_t selected_session = 0;
    const auto number = std::from_chars(input.data(), input.data() + input.size(), selected_session);
    if (number.ec != std::errc{} || number.ptr != input.data() + input.size() || !selected_session) {
        message = "Baseline session must be a positive integer.";
        return;
    }
    auto chosen = make_fingerprint_archive(pending_baseline->snapshot, selected_session, pending_baseline->target);
    if (!chosen) {
        message = chosen.error();
        return;
    }
    chosen->saved_at_unix_us = pending_baseline->saved_at_unix_us;
    pending_baseline = move(*chosen);
    open_comparison();
}

void TuiFingerprint::show_archive(FingerprintArchive loaded) {
    cancel_input();
    archive = move(loaded);
    snapshot = archive->snapshot;
    findings = analyze_fingerprint(snapshot);
    sessions = fingerprint_sessions(snapshot);
    session = archive->session;
    comparison.reset();
    comparing = false;
    comparison_evidence = false;
    parent.reset();
    group_scope.reset();
    clear_packet();
    view = View::Findings;
    selected = 0;
    detail_offset = 0;
    filter.clear();
    category = Category::All;
    rebuild();
    message = "Opened saved fingerprint. Read-only; l returns to live evidence.";
}

void TuiFingerprint::finish_file_input() {
    if (input.empty()) {
        message = "A file path or baseline session is required.";
        return;
    }
    if (input_purpose == Input::Export) {
        export_snapshot();
        return;
    }
    if (input_purpose == Input::BaselineSession) {
        select_baseline_session();
        return;
    }
    auto loaded = load_fingerprint_archive(input);
    if (!loaded) {
        message = loaded.error();
        return;
    }
    if (input_purpose == Input::Open) {
        show_archive(move(*loaded));
        return;
    }
    pending_baseline = move(*loaded);
    const auto baseline_sessions = fingerprint_sessions(pending_baseline->snapshot);
    if (baseline_sessions.size() > 1) {
        input_purpose = Input::BaselineSession;
        input.clear();
        message = "Baseline sessions:";
        for (const auto number : baseline_sessions) {
            message += " " + to_string(number);
        }
    } else {
        open_comparison();
    }
}

void TuiFingerprint::open_comparison() {
    auto result = compare_fingerprint_archives(*pending_baseline, *pending_current);
    if (!result) {
        message = result.error();
        return;
    }
    cancel_input();
    comparison = move(*result);
    comparing = true;
    comparison_evidence = false;
    comparison_after = true;
    comparison_selected = 0;
    detail_offset = 0;
    parent.reset();
    clear_packet();
}

void TuiFingerprint::change_comparison_side() {
    clear_packet();
    view = View::Evidence;
    selected = 0;
    detail_offset = 0;
    rebuild();
    message.clear();
}

void TuiFingerprint::input_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        if (input_overflow || !text_input.ready()) {
            message = text_input.error();
            return;
        }
        if (input_purpose != Input::Filter) {
            finish_file_input();
            return;
        }
        filter = input;
        group_scope.reset();
        cancel_input();
        parent.reset();
        selected = 0;
        detail_offset = 0;
        rebuild();
        message.clear();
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

void TuiFingerprint::select_comparison_side(unsigned char value) {
    if (value == '\t') {
        comparison_after = !comparison_after;
    } else {
        comparison_after = value == '>';
    }
}

void TuiFingerprint::comparison_key(unsigned char value) {
    if (value == 'b') {
        comparing = false;
        comparison.reset();
        view = View::Findings;
        selected = 0;
        detail_offset = 0;
        rebuild();
    } else if (value == '\t' || value == '<' || value == '>') {
        select_comparison_side(value);
        message.clear();
    } else if (value == 'j' || value == 'k') {
        navigate(value == 'j' ? 1 : -1);
    } else if (value == '[' || value == ']') {
        detail_offset = shifted(detail_offset, value == '[' ? -5 : 5, MAXIMUM_FINGERPRINT_DETAIL_LINES);
    } else if ((value == '\r' || value == '\n' || value == 'u') && !comparison->changes.empty()) {
        comparing = false;
        comparison_evidence = true;
        view = View::Evidence;
        selected = 0;
        detail_offset = 0;
        parent.reset();
        rebuild();
        if (value == 'u') {
            open_packet(true);
        }
    }
}

void TuiFingerprint::page_key(unsigned char value) {
    if (value == 'j' || value == 'k') {
        navigate(value == 'j' ? 1 : -1);
    } else if (value == '{' || value == '}' || value == '[' || value == ']') {
        detail_offset = shifted(detail_offset, value == '{' || value == '[' ? -5 : 5, MAXIMUM_FINGERPRINT_DETAIL_LINES);
        paused = true;
    } else if (value == '\r' || value == '\n') {
        if (view == View::Findings) {
            open_evidence();
        } else {
            open_packet(false);
        }
    } else if (value == 'u') {
        open_packet(true);
    } else if (value == '/' && view != View::Packet && !comparison_evidence) {
        input_purpose = Input::Filter;
        input = filter;
        paused = true;
        input_overflow = false;
        text_input.reset();
        message.clear();
    } else if (value == 'e' && view != View::Packet && !comparison_evidence) {
        parent.reset();
        view = view == View::Findings ? View::Evidence : View::Findings;
        selected = 0;
        detail_offset = 0;
        rebuild();
        paused = true;
        message.clear();
    } else if (value == 'a' && !comparison_evidence) {
        session = 0;
        group_scope.reset();
        parent.reset();
        clear_packet();
        view = View::Findings;
        selected = 0;
        detail_offset = 0;
        rebuild();
        paused = true;
        message.clear();
    } else if (value == 'x' && view != View::Packet && !comparison_evidence) {
        filter.clear();
        group_scope.reset();
        parent.reset();
        selected = 0;
        detail_offset = 0;
        rebuild();
        message.clear();
    } else if (value == ' ' && view != View::Packet && !comparison_evidence) {
        if (archive) {
            message = "Saved snapshot is read-only; l returns to live evidence.";
        } else {
            paused = !paused;
            if (!paused) {
                message.clear();
                reload();
            }
        }
    }
}

void TuiFingerprint::key(unsigned char value) {
    if (input_active()) {
        input_key(value);
        return;
    }
    if (value == 'r' && view != View::Findings && !comparing) {
        open_request();
        return;
    }
    if (inspector.visible && value != 'b' && value != '\t' && !(comparison_evidence && (value == '<' || value == '>'))) {
        if (value == 'u') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return;
    }
    if (value >= '1' && value <= '5' && view != View::Packet && !comparing && !comparison_evidence) {
        select_category(static_cast<Category>(value - '1'));
        return;
    }
    if (value == 's' && !comparing && !comparison_evidence) {
        begin_file(Input::Export);
        return;
    }
    if (value == 'o') {
        begin_file(Input::Open);
        return;
    }
    if (value == 'c' && !comparing && !comparison_evidence) {
        begin_file(Input::Compare);
        return;
    }
    if (value == 'm' && view != View::Packet && !comparing && !comparison_evidence) {
        technical_details = !technical_details;
        detail_offset = 0;
        return;
    }
    if (value == 'l') {
        open();
        return;
    }
    if (comparing && comparison) {
        comparison_key(value);
        return;
    }
    if (comparison_evidence && (value == '\t' || value == '<' || value == '>')) {
        select_comparison_side(value);
        change_comparison_side();
        return;
    }
    if (value == '\t') {
        cycle_session();
        return;
    }
    if (value == 'b') {
        back();
        return;
    }
    if (inspector.visible) {
        if (value == 'u') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return;
    }
    page_key(value);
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
        vector<string> result{field_label(fingerprint_signal_name(evidence->signal)) + ": " +
                (evidence->command_tree ? to_string(evidence->command_tree->roots.size()) + " reported root commands" : escaped_value(evidence->value)),
            "Original received server packet | recorded connection " + to_string(source.session),
            "Phase: " + string(source.context.state == ProtocolState::Status ? "Status" : source.context.state == ProtocolState::Configuration ? "Configuration" : "Play") +
                " | protocol " + to_string(source.context.protocol_version),
            "First seen: " + tui_timestamp(source.timestamp_unix_us),
            "Received " + to_string(evidence->observations) + " times | last seen: " + tui_timestamp(evidence->last.timestamp_unix_us)};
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
        vector<string> result{group_label(finding->key) + ": " + to_string(group->size()) + " values",
            "Classification: " + kind_label(finding->kind), "Recorded connection: " + to_string(finding->session) + " (retained source connection; may be closed)",
            "Enter expands this group; select a value to inspect its original evidence.", kind_description(finding->kind)};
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
    vector<string> result{field_label(finding->key) + ": " + escaped_value(technical_details ? finding->value : finding_summary(*finding)), "Classification: " + kind_label(finding->kind)};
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

void TuiFingerprint::render_footer(TuiPage& page, size_t width) const {
    page.message = message;
    page.shortcuts = {"Arrows select | { } details | Esc back"};
    page.actions = {{selected_group() ? "Enter Expand group" : "Enter Evidence", '\r', selected_finding() != nullptr}, {"e All evidence", 'e'}, {"/ Filter", '/'},
        {"x Clear filter", 'x', !filter.empty()}, {"s Export", 's'}, {"o Open saved", 'o'}, {"c Compare", 'c'}, {"l Live", 'l'}};
    if (view == View::Packet) {
        page.actions = {{"u Reply bytes", 'u'}, {"r Request bytes", 'r'}, {"b Evidence", 'b'}, {"l Live", 'l'}};
    } else if (view == View::Evidence) {
        page.actions = {{"Enter Original reply", '\r', selected_evidence() != nullptr}, {"u Reply bytes", 'u', selected_evidence() != nullptr},
            {"r Request bytes", 'r', selected_evidence() != nullptr}, {"b Findings", 'b'}, {"/ Filter", '/'}, {"x Clear filter", 'x', !filter.empty()},
            {"s Export", 's'}, {"o Open saved", 'o'}, {"l Live", 'l'}};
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
            page.sections = {{"1 All", '1', true, category == Category::All}, {"2 Observed", '2', true, category == Category::Observed},
                {"3 Server reports", '3', true, category == Category::Claims}, {"4 Unverified hints", '4', true, category == Category::Inferences},
                {"5 Conflicts", '5', true, category == Category::Conflicts}};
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

void TuiFingerprint::scroll_to(size_t offset) {
    if (inspector.visible) {
        inspector.scroll_to(offset);
        return;
    }
    detail_offset = offset;
}

bool TuiFingerprint::select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend) {
    return inspector.select_at(page, areas, x, y, extend);
}

bool TuiFingerprint::byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse) {
    return inspector.mouse(areas, mouse);
}

void TuiFingerprint::cancel_byte_drag() {
    inspector.cancel_drag();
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
    page.primary.title = view == View::Findings ? (group_scope ? group_label(group_scope->second) : category_name()) : view_name();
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
            const string kind = finding.kind == FingerprintFindingKind::Advertised ? "Report" : finding.kind == FingerprintFindingKind::Observed ? "Observed" :
                finding.kind == FingerprintFindingKind::Conflict ? "Conflict" : "Hint~";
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
            ostringstream row_text;
            row_text << std::left << std::setw(9) << kind << std::setw(9) << ("#" + to_string(finding.session)) <<
                std::setw(static_cast<int>(field_width + 1)) << shown_field << terminal_text(grouped ? "> " + to_string(group->second.size()) + " values | Enter expands" : finding_summary(finding), 512);
            string label = row_text.str();
            page.primary.lines.push_back(move(label));
            page.primary.styles.push_back({{0, page.primary.lines.back().size(), finding.kind == FingerprintFindingKind::Conflict ? TuiTone::Error :
                finding.kind == FingerprintFindingKind::Inferred ? TuiTone::Modified : finding.kind == FingerprintFindingKind::Advertised ? TuiTone::Type : TuiTone::Field}});
        }
    } else {
        for (const auto row : evidence_rows) {
            const auto& evidence = evidence_snapshot().entries[row];
            page.primary.lines.push_back(field_label(fingerprint_signal_name(evidence.signal)) + ": " +
                (evidence.command_tree ? to_string(evidence.command_tree->roots.size()) + " reported commands" : evidence.value) +
                (!session && sessions.size() > 1 ? " | " + recorded_connection(evidence.first.session) : ""));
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
    const bool partial = findings.omitted_evidence || findings.omitted_findings || stats.evicted_evidence || stats.skipped_packets || stats.malformed_packets ||
        stats.rejected_signals;
    if (!technical_details && view == View::Findings && partial) {
        page.secondary.lines.push_back("Coverage: partial | m diagnostics");
    }
    if (technical_details || view != View::Findings) {
        page.secondary.lines.push_back("");
        page.secondary.lines.push_back(string(partial ? "Partial evidence coverage" : "Retained evidence") + " | collector totals (all sessions): " +
            to_string(stats.evidence) + " rows, " + to_string(stats.evicted_evidence) + " evicted, " + to_string(stats.skipped_packets) + " skipped, " +
            to_string(stats.malformed_packets) + " malformed, " + to_string(stats.rejected_signals) + " rejected");
        if (findings.omitted_evidence || findings.omitted_findings) {
            page.secondary.lines.push_back("Analysis omitted: " + to_string(findings.omitted_evidence) + " evidence rows, " + to_string(findings.omitted_findings) +
                " findings. Missing results do not prove absence.");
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
    page.secondary.lines.push_back("Collector totals before/after: evicted " + to_string(before.evicted_evidence) + '/' + to_string(after.evicted_evidence) +
        " | skipped " + to_string(before.skipped_packets) + '/' + to_string(after.skipped_packets) + " | malformed " + to_string(before.malformed_packets) +
        '/' + to_string(after.malformed_packets) + " | rejected " + to_string(before.rejected_signals) + '/' + to_string(after.rejected_signals));
    if (comparison->before.target != comparison->after.target) {
        page.secondary.lines.push_back("Targets differ; differences do not establish a change to the same server.");
    } else {
        page.secondary.lines.push_back("Sessions remain separate; IDs, observation counts and timestamps are not semantic changes.");
    }
    page.message = message;
    page.shortcuts = {"j/k arrows | PgUp/Dn | [ ] details | Tab/< > before-after | Esc packets"};
    page.actions = {{"Enter Evidence", '\r', !comparison->changes.empty()}, {"u Inspect bytes", 'u', !comparison->changes.empty()}, {"b Findings", 'b'}};
    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});
    return page;
}

}
