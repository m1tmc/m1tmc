// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiFingerprint.hpp"

#include "ui/localization/Localization.hpp"

#include "control/FingerprintInspection.hpp"
#include "research/FingerprintContext.hpp"
#include "research/CommandEvidence.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::min;
using std::optional;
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

bool same_finding(const FingerprintFinding& left, const FingerprintFinding& right) {
    return left.session == right.session &&
        left.kind == right.kind &&
        left.key == right.key &&
        left.value == right.value;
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

}

TuiFingerprint::TuiFingerprint(FingerprintWorkspaceAccess access) : access(std::move(access)) {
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
    return category == Category::All ||
        (category == Category::Observed && kind == FingerprintFindingKind::Observed) ||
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
            text += *finding.confidence == FingerprintConfidence::Medium ? community_messages().text("tui.fingerprint.moderate_hint") : community_messages().text("tui.fingerprint.weak_hint");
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

    std::stable_sort(finding_rows.begin(), finding_rows.end(), [&](size_t left, size_t right) {
        const auto& before = findings.findings[left];
        const auto& after = findings.findings[right];

        return std::tuple{finding_order(before.kind), before.session, before.key, before.value} < std::tuple{finding_order(after.kind), after.session, after.key, after.value};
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

        finding_rows = std::move(grouped_rows);
    }

    const auto& source = evidence_snapshot();

    for (size_t index = 0; index < min(source.entries.size(), MAXIMUM_DISPLAYED_EVIDENCE); ++index) {
        const auto& evidence = source.entries[index];

        if (comparison_evidence && comparison) {
            const auto& change = comparison->changes[comparison_selected];
            const auto& side = comparison_after ? change.after : change.before;

            if (std::ranges::none_of(side, [&](const auto& finding) { return std::ranges::find(finding.evidence_ids, evidence.id) != finding.evidence_ids.end(); })) {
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
            message = community_messages().text("tui.fingerprint.supporting_evidence_was_evicted_showing_retained_findings");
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
            message = community_messages().text("tui.fingerprint.selected_evidence_was_evicted_showing_the_retained_evidence_list");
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
        message = community_messages().text("tui.fingerprint.select_a_finding_first");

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
        message = community_messages().text("tui.fingerprint.select_retained_evidence_first_enter_opens_a_finding_s");

        return;
    }

    if (
        !evidence->id ||
        !evidence->first.session ||
        evidence->first.context.direction != PacketDirection::ServerToClient ||
        evidence->first.packet_id != evidence->sample.identifier ||
        evidence->first.session != evidence->last.session
    ) {
        message = community_messages().text("tui.fingerprint.evidence_provenance_does_not_match_an_original_server_packet");

        return;
    }

    if (evidence->sample.payload.size() > MAXIMUM_EVIDENCE_INSPECTION_BYTES) {
        message = community_messages().text("tui.fingerprint.packet_exceeds_the_128_kib_evidence_inspection_limit");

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

        if (!inspector.open(pinned->first.session, packet, community_messages().text("tui.fingerprint.evidence_original", {{"pinned_id", to_string(pinned->id)}}))) {
            message = community_messages().text("tui.fingerprint.byte_inspection_is_limited_to_64_kib_the_original");
        }
    } else {
        inspector.close();
    }
}

void TuiFingerprint::open_request() {
    const auto* evidence = selected_evidence();

    if (!evidence || !evidence->request || !completion_context(*evidence)) {
        message = community_messages().text("tui.fingerprint.no_validated_autocomplete_request_is_retained_for_this_evidence");

        return;
    }

    if (!pinned) {
        pinned = *evidence;
        packet_details = evidence_lines(*pinned);
    }

    const auto& request = *pinned->request;
    const PacketHistoryEntry packet{request.source.play_sequence.value_or(0), request.source.context, request.sample, false};

    if (inspector.open(request.source.session, packet, community_messages().text("tui.fingerprint.evidence_matched_request", {{"pinned_id", to_string(pinned->id)}}))) {
        view = View::Packet;
        paused = true;
        detail_offset = 0;
        message.clear();
    } else {
        message = community_messages().text("tui.fingerprint.could_not_inspect_the_retained_request");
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

    if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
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
            message = community_messages().text("tui.fingerprint.select_one_current_session_with_tab_before_comparing");

            return;
        }

        if (purpose == Input::Compare && archive) {
            current->saved_at_unix_us = archive->saved_at_unix_us;
        }

        pending_current = std::move(*current);
    }

    input_purpose = purpose;
    input.clear();
    text_input.reset();
    paused = true;
    message.clear();

    if (purpose == Input::Export || purpose == Input::Compare) {
        message = community_messages().text("tui.fingerprint.uses_all_retained_evidence_in_the_session_scope_view");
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
    message = community_messages().text("tui.fingerprint.saved_evidence_rows_findings_and_original_samples", {}, count);
}

void TuiFingerprint::select_baseline_session() {
    uint64_t selected_session = 0;
    const auto number = std::from_chars(input.data(), input.data() + input.size(), selected_session);

    if (
        number.ec != std::errc{} ||
        number.ptr != input.data() + input.size() ||
        !selected_session
    ) {
        message = community_messages().text("tui.fingerprint.baseline_session_must_be_a_positive_integer");

        return;
    }

    auto chosen = make_fingerprint_archive(pending_baseline->snapshot, selected_session, pending_baseline->target);

    if (!chosen) {
        message = chosen.error();

        return;
    }

    chosen->saved_at_unix_us = pending_baseline->saved_at_unix_us;
    pending_baseline = std::move(*chosen);
    open_comparison();
}

void TuiFingerprint::show_archive(FingerprintArchive loaded) {
    cancel_input();
    archive = std::move(loaded);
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
    message = community_messages().text("tui.fingerprint.opened_saved_fingerprint_read_only_l_returns_to_live");
}

void TuiFingerprint::finish_file_input() {
    if (input.empty()) {
        message = community_messages().text("tui.fingerprint.a_file_path_or_baseline_session_is_required");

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
        show_archive(std::move(*loaded));

        return;
    }

    pending_baseline = std::move(*loaded);
    const auto baseline_sessions = fingerprint_sessions(pending_baseline->snapshot);

    if (baseline_sessions.size() > 1) {
        input_purpose = Input::BaselineSession;
        input.clear();
        message = community_messages().text("tui.fingerprint.baseline_sessions");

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
    comparison = std::move(*result);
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
        if (!text_input.ready()) {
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
    } else if (
        value == '{' ||
        value == '}' ||
        value == '[' ||
        value == ']'
    ) {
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
            message = community_messages().text("tui.fingerprint.saved_snapshot_is_read_only_l_returns_to_live");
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

    if (
        inspector.visible &&
        value != 'b' &&
        value != '\t' &&
        !(comparison_evidence && (value == '<' || value == '>'))
    ) {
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

}
