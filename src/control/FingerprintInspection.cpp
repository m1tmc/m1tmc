#include "control/FingerprintInspection.hpp"

#include <nlohmann/json.hpp>

#include <sstream>
#include <string_view>

namespace m1tmc {

using nlohmann::json;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;

namespace {

string_view state_name(ProtocolState state) {
    if (state == ProtocolState::Status) return "status";
    if (state == ProtocolState::Configuration) return "configuration";
    return "play";
}

void describe_source(ostringstream& output, string_view label, const FingerprintSource& source) {
    output << "  " << label << ": session=" << source.session << " state=" << state_name(source.context.state) << " s2c protocol=" << source.context.protocol_version;
    output << " id=0x" << std::hex << source.packet_id << std::dec << " timestamp_unix_us=" << source.timestamp_unix_us;
    if (source.play_sequence) output << " play-sequence=" << *source.play_sequence;
    output << '\n';
}

}

string describe_fingerprint(const FingerprintSnapshot& snapshot) {
    if (!snapshot.enabled) return "Fingerprint collection is disabled. Enable the console or TUI before connecting.";
    ostringstream output;
    output << "Passive server evidence; advertised values and observed channels are not verified plugin identities or versions.\n";
    output << snapshot.entries.size() << " matching rows; " << snapshot.stats.evidence << " retained, " << snapshot.stats.payload_bytes << " sample payload bytes, " << snapshot.stats.evicted_evidence << " evicted.\n";
    output << "Relevant packets=" << snapshot.stats.relevant_packets << " malformed=" << snapshot.stats.malformed_packets << " skipped=" << snapshot.stats.skipped_packets << " rejected signals=" << snapshot.stats.rejected_signals << " (collector totals).\n";
    for (const auto& entry : snapshot.entries) {
        output << entry.id << ' ' << fingerprint_signal_name(entry.signal) << '=' << json(entry.value).dump() << " observations=" << entry.observations << '\n';
        describe_source(output, "first", entry.first);
        if (entry.observations > 1) describe_source(output, "last", entry.last);
    }
    if (snapshot.entries.empty()) output << "No retained evidence matches. Status evidence requires a server-list ping through this proxy.\n";
    return output.str();
}

string describe_fingerprint_report(const FingerprintReport& report) {
    if (!report.enabled) return "Fingerprint collection is disabled. Enable the console or TUI before connecting.";
    ostringstream output;
    output << "Passive fingerprint findings; confidence describes inference strength, not verified installation.\n";
    output << report.findings.size() << " findings from " << report.analyzed_evidence << " evidence rows. Exact plugin inventory and versions are undetermined.\n";
    output << "Collector totals: relevant=" << report.stats.relevant_packets << " malformed=" << report.stats.malformed_packets << " skipped=" << report.stats.skipped_packets << " evicted=" << report.stats.evicted_evidence << " rejected signals=" << report.stats.rejected_signals << ".\n";
    if (report.omitted_evidence || report.stats.malformed_packets || report.stats.skipped_packets || report.stats.evicted_evidence || report.stats.rejected_signals) {
        output << "Evidence coverage is partial; analysis omitted " << report.omitted_evidence << " rows. Collector totals cover all sessions; absent evidence does not prove absence of software.\n";
    }
    for (const auto& finding : report.findings) {
        output << "session=" << finding.session << ' ' << fingerprint_finding_kind_name(finding.kind) << ' ' << finding.key << '=' << json(finding.value).dump();
        if (finding.confidence) output << " confidence=" << fingerprint_confidence_name(*finding.confidence);
        output << " evidence=";
        for (size_t index = 0; index < finding.evidence_ids.size(); ++index) output << (index ? "," : "") << finding.evidence_ids[index];
        output << '\n' << "  " << finding.reason << '\n';
    }
    if (report.findings.empty()) output << "No retained evidence matches. Status evidence requires a server-list ping through this proxy.\n";
    output << "Use fingerprint-evidence [session] for the original claims and packet provenance.\n";
    return output.str();
}

}
