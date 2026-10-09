#include "ui/TuiFingerprint.hpp"
#include "ui/TuiModel.hpp"
#include "control/FingerprintInspection.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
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
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

size_t shifted(size_t index, int offset, size_t count) {
    return count ? static_cast<size_t>(clamp(static_cast<long long>(index) + offset, 0LL, static_cast<long long>(count - 1))) : 0;
}

string folded(string_view value) {
    string result(value);
    for (char& character : result) if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return result;
}

string escaped_value(string_view value) {
    return json(value).dump(-1, ' ', true, json::error_handler_t::replace);
}

bool same_finding(const FingerprintFinding& left, const FingerprintFinding& right) {
    return left.session == right.session && left.kind == right.kind && left.key == right.key && left.value == right.value;
}

int finding_order(FingerprintFindingKind kind) {
    if (kind == FingerprintFindingKind::Inferred) return 0;
    if (kind == FingerprintFindingKind::Conflict) return 1;
    return kind == FingerprintFindingKind::Advertised ? 2 : 3;
}

vector<string> lines(string_view text) {
    vector<string> result;
    istringstream input{string(text)};
    for (string line; getline(input, line);) result.push_back(move(line));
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
    visible = paused = false;
    clear_packet();
    cancel_input();
    snapshot = {};
    findings = {};
    finding_rows.clear();
    evidence_rows.clear();
    sessions.clear();
    parent.reset();
    session = selected = detail_offset = 0;
    view = View::Findings;
    filter.clear();
    message.clear();
}

void TuiFingerprint::refresh() {
    if (visible && !paused && !editing_filter) reload();
}

const FingerprintFinding* TuiFingerprint::selected_finding() const {
    if (parent) return &*parent;
    return view == View::Findings && selected < finding_rows.size() ? &findings.findings[finding_rows[selected]] : nullptr;
}

const FingerprintEvidence* TuiFingerprint::selected_evidence() const {
    if (pinned) return &*pinned;
    return view != View::Findings && selected < evidence_rows.size() ? &snapshot.entries[evidence_rows[selected]] : nullptr;
}

void TuiFingerprint::rebuild() {
    finding_rows.clear();
    evidence_rows.clear();
    const auto query = folded(filter);
    for (size_t index = 0; index < findings.findings.size(); ++index) {
        const auto& finding = findings.findings[index];
        const auto text = folded(finding.key + " " + finding.value + " " + string(fingerprint_finding_kind_name(finding.kind)) + " " + (finding.confidence ? string(fingerprint_confidence_name(*finding.confidence)) : ""));
        if ((!session || finding.session == session) && (query.empty() || text.contains(query))) finding_rows.push_back(index);
    }
    std::stable_sort(finding_rows.begin(), finding_rows.end(), [&](size_t left, size_t right) { return finding_order(findings.findings[left].kind) < finding_order(findings.findings[right].kind); });
    for (size_t index = 0; index < min(snapshot.entries.size(), size_t{128}); ++index) {
        const auto& evidence = snapshot.entries[index];
        if (session && evidence.first.session != session) continue;
        if (parent) {
            if (evidence.first.session != parent->session || std::ranges::find(parent->evidence_ids, evidence.id) == parent->evidence_ids.end()) continue;
        } else if (!query.empty() && !folded(string(fingerprint_signal_name(evidence.signal)) + " " + evidence.value).contains(query)) continue;
        evidence_rows.push_back(index);
    }
    const size_t count = view == View::Findings ? finding_rows.size() : evidence_rows.size();
    selected = min(selected, count ? count - 1 : 0);
}

void TuiFingerprint::reload() {
    const auto* old_finding = selected_finding();
    const auto previous = old_finding ? optional<FingerprintFinding>{*old_finding} : optional<FingerprintFinding>{};
    const auto* old_evidence = selected_evidence();
    const auto evidence_id = old_evidence ? old_evidence->id : 0;
    snapshot = access.snapshot ? access.snapshot() : FingerprintSnapshot{};
    findings = analyze_fingerprint(snapshot);
    sessions.clear();
    for (const auto& evidence : snapshot.entries) if (evidence.first.session) sessions.push_back(evidence.first.session);
    std::ranges::sort(sessions);
    const auto duplicates = std::ranges::unique(sessions);
    sessions.erase(duplicates.begin(), duplicates.end());
    if (parent) {
        const auto found = std::ranges::find_if(findings.findings, [&](const auto& finding) { return same_finding(finding, *parent); });
        if (found != findings.findings.end()) parent = *found;
        else { parent.reset(); clear_packet(); view = View::Findings; message = "Supporting evidence was evicted; showing retained findings."; }
    }
    rebuild();
    if (view == View::Findings && previous) {
        const auto found = std::ranges::find_if(finding_rows, [&](size_t index) { return same_finding(findings.findings[index], *previous); });
        if (found != finding_rows.end()) selected = static_cast<size_t>(found - finding_rows.begin());
    } else if (view == View::Evidence && evidence_id) {
        const auto found = std::ranges::find_if(evidence_rows, [&](size_t index) { return snapshot.entries[index].id == evidence_id; });
        if (found != evidence_rows.end()) selected = static_cast<size_t>(found - evidence_rows.begin());
        else message = "Selected evidence was evicted; showing the retained evidence list.";
    }
}

void TuiFingerprint::cycle_session() {
    const auto current = std::ranges::find(sessions, session);
    session = !session ? (sessions.empty() ? 0 : sessions.front()) : current != sessions.end() && current + 1 != sessions.end() ? *(current + 1) : 0;
    parent.reset();
    clear_packet();
    view = View::Findings;
    selected = detail_offset = 0;
    rebuild();
    paused = true;
    message.clear();
}

void TuiFingerprint::open_evidence() {
    const auto* finding = selected_finding();
    if (!finding) { message = "Select a finding first."; return; }
    parent = *finding;
    view = View::Evidence;
    selected = detail_offset = 0;
    rebuild();
    paused = true;
    message.clear();
}

void TuiFingerprint::open_packet(bool bytes) {
    const auto* evidence = selected_evidence();
    if (!evidence) { message = "Select retained evidence first; Enter opens a finding's evidence."; return; }
    if (!evidence->id || !evidence->first.session || evidence->first.context.direction != PacketDirection::ServerToClient || evidence->first.packet_id != evidence->sample.identifier || evidence->first.session != evidence->last.session) { message = "Evidence provenance does not match an original server packet."; return; }
    if (evidence->sample.payload.size() > 128 * 1024) { message = "Packet exceeds the 128 KiB evidence inspection limit."; return; }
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
        if (!inspector.open(pinned->first.session, packet, "evidence " + to_string(pinned->id) + " original")) message = "Byte inspection is limited to 64 KiB; the original evidence sample remains retained.";
    } else inspector.close();
}

void TuiFingerprint::back() {
    if (inspector.visible) { inspector.close(); return; }
    if (view == View::Packet) { clear_packet(); view = View::Evidence; }
    else if (view == View::Evidence) {
        const auto previous = parent;
        parent.reset();
        view = View::Findings;
        selected = 0;
        rebuild();
        if (previous) {
            const auto found = std::ranges::find_if(finding_rows, [&](size_t index) { return same_finding(findings.findings[index], *previous); });
            if (found != finding_rows.end()) selected = static_cast<size_t>(found - finding_rows.begin());
        }
    }
    detail_offset = 0;
    message.clear();
}

void TuiFingerprint::navigate(int offset) {
    if (editing_filter) return;
    if (inspector.visible) { inspector.navigate(offset); return; }
    if (view == View::Packet) detail_offset = shifted(detail_offset, offset, 8192);
    else { selected = shifted(selected, offset, view == View::Findings ? finding_rows.size() : evidence_rows.size()); detail_offset = 0; }
    paused = true;
}

bool TuiFingerprint::input_active() const { return editing_filter; }
void TuiFingerprint::cancel_input() { editing_filter = input_overflow = false; input.clear(); }

void TuiFingerprint::paste_character(unsigned char value) {
    if (!editing_filter || value < 32 || value > 126) return;
    if (input_overflow || input.size() >= 128) { input_overflow = true; message = "Filter exceeds 128 characters; Ctrl+U clears or Esc cancels."; return; }
    input.push_back(static_cast<char>(value));
}

void TuiFingerprint::escape(string_view sequence) {
    if (editing_filter) return;
    if (inspector.visible) { inspector.escape(sequence); return; }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") navigate(-1);
    else if (sequence == "\x1b[B" || sequence == "\x1bOB") navigate(1);
    else if (sequence == "\x1b[5~") navigate(-10);
    else if (sequence == "\x1b[6~") navigate(10);
    else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") navigate(-10000);
    else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") navigate(10000);
}

void TuiFingerprint::key(unsigned char value) {
    if (editing_filter) {
        if (value == '\r' || value == '\n') {
            if (input_overflow) return;
            filter = input;
            cancel_input();
            parent.reset();
            selected = detail_offset = 0;
            rebuild();
            message.clear();
        } else if (value == 21) { input.clear(); input_overflow = false; message.clear(); }
        else if (value == 127 || value == 8) { if (!input.empty()) input.pop_back(); }
        else paste_character(value);
        return;
    }
    if (value == '\t') { cycle_session(); return; }
    if (value == 'b') { back(); return; }
    if (inspector.visible) { if (value == 'u') inspector.close(); else inspector.key(value); return; }
    if (value == 'j' || value == 'k') navigate(value == 'j' ? 1 : -1);
    else if (value == '{' || value == '}' || value == '[' || value == ']') { detail_offset = shifted(detail_offset, value == '{' || value == '[' ? -5 : 5, 8192); paused = true; }
    else if (value == '\r' || value == '\n') { if (view == View::Findings) open_evidence(); else open_packet(false); }
    else if (value == 'u') open_packet(true);
    else if (value == '/' && view != View::Packet) { editing_filter = true; input = filter; paused = true; input_overflow = false; message.clear(); }
    else if (value == 'e' && view != View::Packet) { parent.reset(); view = view == View::Findings ? View::Evidence : View::Findings; selected = detail_offset = 0; rebuild(); paused = true; message.clear(); }
    else if (value == 'a') { session = 0; parent.reset(); clear_packet(); view = View::Findings; selected = detail_offset = 0; rebuild(); paused = true; message.clear(); }
    else if (value == 'x' && view != View::Packet) { filter.clear(); parent.reset(); selected = detail_offset = 0; rebuild(); message.clear(); }
    else if (value == ' ' && view != View::Packet) { paused = !paused; if (!paused) { message.clear(); reload(); } }
}

vector<string> TuiFingerprint::details() const {
    if (view == View::Packet) return packet_details;
    if (view == View::Evidence) {
        const auto* evidence = selected_evidence();
        return evidence ? lines(describe_fingerprint_packet(*evidence)) : vector<string>{"No retained evidence matches this selection."};
    }
    const auto* finding = selected_finding();
    if (!finding) return {snapshot.enabled ? "No retained findings match. A server-list ping through this proxy supplies Status evidence." : "Fingerprint collection is unavailable. Enable the console or TUI before connecting."};
    vector<string> result{"Session: " + to_string(finding->session), "Kind: " + string(fingerprint_finding_kind_name(finding->kind)), "Key: " + finding->key, "Value: " + escaped_value(finding->value)};
    if (finding->confidence) result.push_back("Confidence: " + string(fingerprint_confidence_name(*finding->confidence)) + " (inference strength; installation is unverified)");
    result.push_back("Reason: " + finding->reason);
    string ids = "Evidence IDs: ";
    for (const auto id : finding->evidence_ids) ids += (ids.back() == ' ' ? "" : ", ") + to_string(id);
    result.push_back(move(ids));
    result.emplace_back("Enter lists the original supporting evidence.");
    return result;
}

vector<string> TuiFingerprint::render(vector<string> screen, size_t columns) {
    if (screen.size() < 24 || columns < 80) return {"Fingerprint browser needs 80 columns and 24 rows."};
    const auto capture = screen[screen.size() - 6];
    const size_t width = columns - 1;
    if (inspector.visible) {
        screen = inspector.render(move(screen), columns);
        if (pinned && pinned->first.context.state != ProtocolState::Play) screen[1] = "Name: " + string(pinned->first.context.state == ProtocolState::Status ? "status_response | state=status" : "custom_payload | state=configuration") + " | s2c | protocol " + to_string(pinned->first.context.protocol_version) + " | " + to_string(pinned->sample.payload.size()) + " payload bytes";
        screen.back() = "u/b details | Tab session | Esc packets | Read-only original | q quit";
        for (auto& line : screen) line = terminal_text(line, width);
        return screen;
    }
    std::ranges::fill(screen, "");
    screen[0] = "m1tmc | FINGERPRINT " + string(view == View::Findings ? "FINDINGS" : view == View::Evidence ? "EVIDENCE" : "PACKET") + (paused ? " | PAUSED SNAPSHOT" : " | LIVE");
    screen[1] = "Passive received originals; claims can be customized. Exact plugin inventory and versions are undetermined.";
    screen[2] = string(session ? "Session " + to_string(session) : "All retained sessions") + " | findings " + to_string(finding_rows.size()) + " | evidence " + to_string(evidence_rows.size()) + " | filter: " + (filter.empty() ? "any" : filter);
    screen[3] = parent ? "Supporting evidence for " + parent->key + "=" + escaped_value(parent->value) : "Findings stay scoped to their source session; repeated packets do not increase confidence.";
    const size_t left_width = min(columns * 2 / 5, size_t{60});
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = screen.size() - 10;
    vector<string> wrapped;
    for (const auto& line : details()) {
        const auto safe = terminal_text(line, 32768);
        if (safe.empty()) wrapped.emplace_back("");
        for (size_t start = 0; start < safe.size(); start += right_width) wrapped.push_back(safe.substr(start, right_width));
    }
    detail_offset = min(detail_offset, wrapped.size() > body_rows ? wrapped.size() - body_rows : 0);
    const size_t first = selected >= body_rows ? selected - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        const size_t item = first + row;
        string left;
        if (view == View::Findings && item < finding_rows.size()) {
            const auto& finding = findings.findings[finding_rows[item]];
            left = string(item == selected ? "> " : "  ") + "s" + to_string(finding.session) + " " + (finding.confidence ? string(fingerprint_confidence_name(*finding.confidence)) : finding.kind == FingerprintFindingKind::Conflict ? "conflict" : finding.kind == FingerprintFindingKind::Observed ? "seen" : "claim") + " " + finding.value + " | " + finding.key;
        } else if (view != View::Findings && item < evidence_rows.size()) {
            const auto& evidence = snapshot.entries[evidence_rows[item]];
            left = string(item == selected ? "> " : "  ") + "#" + to_string(evidence.id) + " s" + to_string(evidence.first.session) + " " + evidence.value;
        }
        auto padded = terminal_text(left, left_width);
        padded.resize(left_width, ' ');
        screen[4 + row] = padded + " | " + (detail_offset + row < wrapped.size() ? wrapped[detail_offset + row] : "");
    }
    const auto& stats = snapshot.stats;
    const bool partial = findings.omitted_evidence || stats.evicted_evidence || stats.skipped_packets || stats.malformed_packets || stats.rejected_signals;
    screen[screen.size() - 6] = capture;
    screen[screen.size() - 5] = string(partial ? "Partial evidence coverage" : "Retained evidence") + " | collector totals: " + to_string(stats.evidence) + " rows, " + to_string(stats.evicted_evidence) + " evicted, " + to_string(stats.skipped_packets) + " skipped, " + to_string(stats.malformed_packets) + " malformed";
    screen[screen.size() - 4] = "Read-only originals | closed-session evidence remains until eviction or proxy exit";
    screen[screen.size() - 3] = view == View::Findings ? "Enter supporting evidence | e all evidence | / filter | x clear | [ ] details" : view == View::Packet ? "u bytes | b evidence | [ ] details | Read-only original packet" : "Enter packet | u bytes | b findings | / filter | [ ] details";
    screen[screen.size() - 2] = editing_filter ? "Filter (Enter apply, Ctrl+U clear, Esc cancel): " + input : message;
    if (editing_filter && !message.empty()) screen[screen.size() - 3] = message;
    screen.back() = view == View::Packet ? "j/k scroll | u bytes | b evidence | Tab session | Esc packets | q quit" : "j/k arrows PgUp/Dn | Space live/pause | Tab session | a all | Esc packets | q quit";
    for (auto& line : screen) line = terminal_text(line, width);
    return screen;
}

}
