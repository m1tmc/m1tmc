#include "ui/TuiFingerprint.hpp"
#include "research/FingerprintContext.hpp"
#include "ui/TuiModel.hpp"
#include "control/FingerprintInspection.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <set>
#include <sstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::clamp;
using std::getline;
using std::istringstream;
using std::min;
using std::move;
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
constexpr size_t MAXIMUM_DETAIL_LINE_CHARACTERS = 32 * 1024;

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
    if (kind == FingerprintFindingKind::Inferred) {
        return 0;
    }
    if (kind == FingerprintFindingKind::Conflict) {
        return 1;
    }
    return kind == FingerprintFindingKind::Advertised ? 2 : 3;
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

TuiFingerprint::TuiFingerprint(FingerprintWorkspaceAccess access) : access(move(access)) {}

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
    evidence_rows.clear();
    sessions.clear();
    parent.reset();
    session = 0;
    selected = 0;
    detail_offset = 0;
    view = View::Findings;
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

void TuiFingerprint::rebuild() {
    finding_rows.clear();
    evidence_rows.clear();
    const auto query = folded(filter);
    for (size_t index = 0; index < findings.findings.size(); ++index) {
        const auto& finding = findings.findings[index];
        auto text = folded(finding.key + " " + finding.value + " " + string(fingerprint_finding_kind_name(finding.kind)) + " " + (finding.confidence ? string(fingerprint_confidence_name(*finding.confidence)) : ""));
        for (const auto& match : finding.signature_matches) {
            text += " " + folded(match.signature + " " + match.signal + " " + match.value);
        }
        if ((!session || finding.session == session) && (query.empty() || text.contains(query))) {
            finding_rows.push_back(index);
        }
    }
    std::stable_sort(finding_rows.begin(), finding_rows.end(), [&](size_t left, size_t right) { return finding_order(findings.findings[left].kind) < finding_order(findings.findings[right].kind); });
    set<uint64_t> supporting;
    for (const auto index : finding_rows) {
        supporting.insert(findings.findings[index].evidence_ids.begin(), findings.findings[index].evidence_ids.end());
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
            auto text = folded(string(fingerprint_signal_name(evidence.signal)) + " " + evidence.value);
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

void TuiFingerprint::reload() {
    if (archive) {
        return;
    }
    const auto* old_finding = selected_finding();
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
        const auto found = std::ranges::find_if(finding_rows, [&](size_t index) { return same_finding(findings.findings[index], *previous); });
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
    clear_packet();
    view = View::Findings;
    selected = 0;
    detail_offset = 0;
    rebuild();
    paused = true;
    message.clear();
}

void TuiFingerprint::open_evidence() {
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
    if (!evidence->id || !evidence->first.session || evidence->first.context.direction != PacketDirection::ServerToClient || evidence->first.packet_id != evidence->sample.identifier || evidence->first.session != evidence->last.session) {
        message = "Evidence provenance does not match an original server packet.";
        return;
    }
    if (evidence->sample.payload.size() > MAXIMUM_EVIDENCE_INSPECTION_BYTES) {
        message = "Packet exceeds the 128 KiB evidence inspection limit.";
        return;
    }
    if (!pinned) {
        pinned = *evidence;
        packet_details = lines(describe_fingerprint_packet(*pinned));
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
        packet_details = lines(describe_fingerprint_packet(*pinned));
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

void TuiFingerprint::back() {
    if (inspector.visible) {
        inspector.close();
        return;
    }
    if (view == View::Packet) {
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
    input.clear();
    pending_current.reset();
    pending_baseline.reset();
    message.clear();
}

void TuiFingerprint::paste_character(unsigned char value) {
    if (!input_active() || value < ' ' || value > '~') {
        return;
    }
    const size_t limit = input_purpose == Input::Filter ? MAXIMUM_FILTER_CHARACTERS : MAXIMUM_ARCHIVE_PATH_CHARACTERS;
    if (input_overflow || input.size() >= limit) {
        input_overflow = true;
        message = "Input exceeds " + to_string(limit) + " characters; Ctrl+U clears or Esc cancels.";
        return;
    }
    input.push_back(static_cast<char>(value));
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
    paused = true;
    message.clear();
}

void TuiFingerprint::export_snapshot() {
    const auto result = save_fingerprint_archive(input, *pending_current);
    if (!result) {
        message = result.error();
        return;
    }
    const auto count = pending_current->snapshot.entries.size();
    cancel_input();
    message = "Saved " + to_string(count) + " evidence rows, findings and original samples. Nothing sent.";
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
    clear_packet();
    view = View::Findings;
    selected = 0;
    detail_offset = 0;
    filter.clear();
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
        if (input_overflow) {
            return;
        }
        if (input_purpose != Input::Filter) {
            finish_file_input();
            return;
        }
        filter = input;
        cancel_input();
        parent.reset();
        selected = 0;
        detail_offset = 0;
        rebuild();
        message.clear();
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        input_overflow = false;
        message.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (!input.empty()) {
            input.pop_back();
        }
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
        return evidence ? lines(describe_fingerprint_packet(*evidence)) : vector<string>{"No retained evidence matches this selection."};
    }
    const auto* finding = selected_finding();
    if (!finding) {
        return {snapshot.enabled ? "No retained findings match. A server-list ping through this proxy supplies Status evidence." : "Fingerprint collection is unavailable. Start with --tui on before connecting."};
    }
    vector<string> result{"Session: " + to_string(finding->session), "Kind: " + string(fingerprint_finding_kind_name(finding->kind)), "Key: " + finding->key, "Value: " + escaped_value(finding->value)};
    if (finding->confidence) {
        result.push_back("Confidence: " + string(fingerprint_confidence_name(*finding->confidence)) + " (inference strength; installation is unverified)");
    }
    result.push_back("Reason: " + finding->reason);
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
    result.emplace_back("Enter lists the original supporting evidence.");
    return result;
}

string TuiFingerprint::view_name() const {
    switch (view) {
        case View::Findings:
            return "FINDINGS";
        case View::Evidence:
            return "EVIDENCE";
        case View::Packet:
            return "PACKET";
    }
    return {};
}

string TuiFingerprint::snapshot_label() const {
    if (comparison_evidence) {
        return comparison_after ? " | AFTER SNAPSHOT" : " | BEFORE SNAPSHOT";
    }
    if (archive) {
        return " | SAVED SNAPSHOT";
    }
    return paused ? " | PAUSED SNAPSHOT" : " | LIVE";
}

string TuiFingerprint::source_label() const {
    if (comparison_evidence) {
        return "Comparison evidence | " + comparison->changes[comparison_selected].key + " | Tab switches before/after";
    }
    if (parent) {
        return "Supporting evidence for " + parent->key + "=" + escaped_value(parent->value);
    }
    if (archive) {
        return "Saved target: " + escaped_value(archive->target) + " | saved_at_unix_us=" + to_string(archive->saved_at_unix_us);
    }
    return "Source sessions remain separate; repeated packets do not raise confidence.";
}

string TuiFingerprint::finding_label(const FingerprintFinding& finding) const {
    if (finding.confidence) {
        return string(fingerprint_confidence_name(*finding.confidence));
    }
    if (finding.kind == FingerprintFindingKind::Conflict) {
        return "conflict";
    }
    if (finding.kind == FingerprintFindingKind::Observed) {
        return "seen";
    }
    return "claim";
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

string TuiFingerprint::input_label() const {
    switch (input_purpose) {
        case Input::Export:
            return "Export path: ";
        case Input::Open:
            return "Open path: ";
        case Input::BaselineSession:
            return "Baseline session: ";
        default:
            return "Baseline path: ";
    }
}

void TuiFingerprint::render_footer(vector<string>& screen, size_t width) const {
    screen[screen.size() - 4] = "s export | o saved | c compare | l live";
    if (view == View::Findings) {
        screen[screen.size() - 3] = "Enter evidence | e all evidence | / filter | x clear | [ ] details";
    } else if (view == View::Packet) {
        screen[screen.size() - 3] = "u reply bytes | r request bytes | b evidence | [ ] details | Read-only";
    } else if (comparison_evidence) {
        screen[screen.size() - 3] = "Enter packet | u reply | r request | b comparison | Tab before/after";
    } else {
        screen[screen.size() - 3] = "Enter packet | u reply bytes | r request bytes | b findings | / filter";
    }
    const string prompt = input_prompt();
    screen[screen.size() - 2] = input_active() ? prompt + " (Enter apply, Ctrl+U clear, Esc cancel): " + input : message;
    if (input_active() && input_purpose != Input::Filter) {
        const string label = input_label();
        const size_t available = width - label.size();
        screen[screen.size() - 2] = label + (input.size() > available ? "..." + input.substr(input.size() - available + 3) : input);
        screen[screen.size() - 3] = "Enter apply | Ctrl+U clear | Esc cancel | File paths accept spaces";
    }
    if (input_active() && !message.empty()) {
        screen[screen.size() - 3] = message;
    }
    if (comparison_evidence) {
        screen.back() = "j/k arrows | Tab before/after | b previous view | Esc packets | q quit";
    } else if (view == View::Packet) {
        screen.back() = "j/k scroll | u bytes | b evidence | Tab session | Esc packets | q quit";
    } else {
        screen.back() = "j/k arrows PgUp/Dn | Space live/pause | Tab session | a all | Esc packets | q quit";
    }
}

vector<string> TuiFingerprint::render(vector<string> screen, size_t columns) {
    if (screen.size() < MINIMUM_TERMINAL_ROWS || columns < MINIMUM_TERMINAL_COLUMNS) {
        return {"Fingerprint browser needs 80 columns and 24 rows."};
    }
    if (comparing && comparison && !input_active()) {
        return render_comparison(move(screen), columns);
    }
    const size_t width = columns - 1;
    if (inspector.visible) {
        screen = inspector.render(move(screen), columns);
        if (pinned && pinned->first.context.state != ProtocolState::Play) {
            screen[1] = "Name: " + string(pinned->first.context.state == ProtocolState::Status ? "status_response | state=status" : "custom_payload | state=configuration") + " | s2c | protocol " + to_string(pinned->first.context.protocol_version) + " | " + to_string(pinned->sample.payload.size()) + " payload bytes";
        }
        screen.back() = comparison_evidence ? "u/b details | r request bytes | Tab before/after | Esc packets | Read-only | q quit" : "u/b details | r request bytes | Tab session | Esc packets | Read-only | q quit";
        for (auto& line : screen) {
            line = terminal_text(line, width);
        }
        return screen;
    }
    std::ranges::fill(screen, "");
    screen[0] = "FINGERPRINT " + view_name() + snapshot_label();
    screen[1] = "Passive evidence | channels alone do not prove plugin installation";
    screen[2] = string(session ? "Session " + to_string(session) : "All retained sessions") + " | findings " + to_string(finding_rows.size()) + " | evidence " + to_string(evidence_rows.size()) + " | filter: " + (filter.empty() ? "any" : filter);
    if (comparison_evidence) {
        screen[2] = string(comparison_after ? "After session " : "Before session ") + to_string((comparison_after ? comparison->after : comparison->before).session) + " | " + to_string(evidence_rows.size()) + " supporting evidence rows";
    }
    screen[3] = source_label();
    const size_t left_width = min(columns * 2 / 5, size_t{60});
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = screen.size() - 9;
    vector<string> wrapped;
    for (const auto& line : details()) {
        const auto safe = terminal_text(line, MAXIMUM_DETAIL_LINE_CHARACTERS);
        if (safe.empty()) {
            wrapped.emplace_back("");
        }
        for (size_t start = 0; start < safe.size(); start += right_width) {
            wrapped.push_back(safe.substr(start, right_width));
        }
    }
    detail_offset = min(detail_offset, wrapped.size() > body_rows ? wrapped.size() - body_rows : 0);
    const size_t first = selected >= body_rows ? selected - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        const size_t item = first + row;
        string left;
        if (view == View::Findings && item < finding_rows.size()) {
            const auto& finding = findings.findings[finding_rows[item]];
            left = string(item == selected ? "> " : "  ") + "s" + to_string(finding.session) + " " + finding_label(finding) + " " + finding.value + " | " + finding.key;
        } else if (view != View::Findings && item < evidence_rows.size()) {
            const auto& evidence = evidence_snapshot().entries[evidence_rows[item]];
            left = string(item == selected ? "> " : "  ") + "#" + to_string(evidence.id) + " s" + to_string(evidence.first.session) + " " + evidence.value;
        }
        auto padded = terminal_text(left, left_width);
        padded.resize(left_width, ' ');
        screen[4 + row] = padded + " | " + (detail_offset + row < wrapped.size() ? wrapped[detail_offset + row] : "");
    }
    const auto& stats = evidence_snapshot().stats;
    const bool partial = findings.omitted_evidence || findings.omitted_findings || stats.evicted_evidence || stats.skipped_packets || stats.malformed_packets || stats.rejected_signals;
    screen[screen.size() - 5] = string(partial ? "Partial evidence coverage" : "Retained evidence") + " | collector totals: " + to_string(stats.evidence) + " rows, " + to_string(stats.evicted_evidence) + " evicted, " + to_string(stats.skipped_packets) + " skipped, " + to_string(stats.malformed_packets) + " malformed";
    render_footer(screen, width);
    for (auto& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

vector<string> TuiFingerprint::render_comparison(vector<string> screen, size_t columns) {
    const size_t width = columns - 1;
    std::ranges::fill(screen, "");
    screen[0] = "FINGERPRINT COMPARISON | READ-ONLY SNAPSHOTS";
    screen[1] = "Before session " + to_string(comparison->before.session) + " -> after session " + to_string(comparison->after.session) + " | Enter inspects " + (comparison_after ? "AFTER" : "BEFORE") + " evidence";
    screen[2] = "Before target: " + escaped_value(comparison->before.target) + " | After target: " + escaped_value(comparison->after.target);
    screen[3] = "Not observed means absent from this retained sample; it does not prove removal.";
    const size_t left_width = min(columns * 2 / 5, size_t{60});
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = screen.size() - 9;
    vector<string> wrapped;
    const auto description = comparison->changes.empty() ? "No retained finding groups on either side." : describe_fingerprint_change(*comparison, comparison->changes[comparison_selected]);
    for (const auto& line : lines(description)) {
        const auto safe = terminal_text(line, MAXIMUM_DETAIL_LINE_CHARACTERS);
        if (safe.empty()) {
            wrapped.emplace_back();
        }
        for (size_t index = 0; index < safe.size(); index += right_width) {
            wrapped.push_back(safe.substr(index, right_width));
        }
    }
    detail_offset = min(detail_offset, wrapped.size() > body_rows ? wrapped.size() - body_rows : 0);
    const size_t first = comparison_selected >= body_rows ? comparison_selected - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        const size_t index = first + row;
        string left;
        if (index < comparison->changes.size()) {
            const auto& change = comparison->changes[index];
            left = string(index == comparison_selected ? "> " : "  ") + string(fingerprint_change_name(change.change)) + " " + change.key + " | " + string(fingerprint_finding_kind_name(change.kind));
        }
        auto padded = terminal_text(left, left_width);
        padded.resize(left_width, ' ');
        screen[4 + row] = padded + " | " + (detail_offset + row < wrapped.size() ? wrapped[detail_offset + row] : "");
    }
    const auto& before = comparison->before.snapshot.stats;
    const auto& after = comparison->after.snapshot.stats;
    screen[screen.size() - 5] = "Collector totals before/after: evicted " + to_string(before.evicted_evidence) + "/" + to_string(after.evicted_evidence) + " | skipped " + to_string(before.skipped_packets) + "/" + to_string(after.skipped_packets) + " | malformed " + to_string(before.malformed_packets) + "/" + to_string(after.malformed_packets) + " | rejected " + to_string(before.rejected_signals) + "/" + to_string(after.rejected_signals);
    screen[screen.size() - 4] = comparison->before.target != comparison->after.target ? "Targets differ; differences do not establish a change to the same server." : "Sessions remain separate; IDs, observation counts and timestamps are not semantic changes.";
    screen[screen.size() - 3] = "Enter supporting originals | u first evidence bytes | Tab/< > before/after";
    screen[screen.size() - 2] = message;
    screen.back() = "j/k arrows PgUp/Dn | [ ] details | b fingerprints | Esc packets | q quit";
    for (auto& line : screen) {
        line = terminal_text(line, width);
    }
    return screen;
}

}
