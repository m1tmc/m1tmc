#include "control/FingerprintInspection.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace m1tmc {

using nlohmann::json;
using std::dec;
using std::hex;
using std::min;
using std::ostringstream;
using std::setfill;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::setw;

namespace {

string_view state_name(ProtocolState state) {
    if (state == ProtocolState::Status) return "status";
    if (state == ProtocolState::Configuration) return "configuration";
    return "play";
}

void describe_source(ostringstream& output, string_view label, const FingerprintSource& source) {
    output << "  " << label << ": session=" << source.session << " state=" << state_name(source.context.state) << " s2c protocol=" << source.context.protocol_version;
    output << " id=0x" << hex << source.packet_id << dec << " timestamp_unix_us=" << source.timestamp_unix_us;
    if (source.play_sequence) output << " play-sequence=" << *source.play_sequence;
    output << '\n';
}

bool bounded_document(string_view text) {
    size_t depth = 0;
    bool quoted = false, escaped = false;
    for (const char value : text) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (value == '\\') escaped = true;
            else if (value == '"') quoted = false;
        } else if (value == '"') quoted = true;
        else if (value == '{' || value == '[') { if (++depth > 32) return false; }
        else if ((value == '}' || value == ']') && depth) --depth;
    }
    return true;
}

string escaped_value(string_view text) {
    return json(text).dump(-1, ' ', true, json::error_handler_t::replace);
}

bool valid_text(string_view text) {
    try { static_cast<void>(json(text).dump()); return true; }
    catch (const json::exception&) { return false; }
}

void describe_document(ostringstream& output, string_view text) {
    if (text.size() > 32768) { output << "JSON display exceeds 32 KiB; the original payload remains retained.\n"; return; }
    const auto document = bounded_document(text) ? json::parse(text, nullptr, false) : json(json::value_t::discarded);
    const auto formatted = document.is_discarded() ? escaped_value(text) : document.dump(2, ' ', true, json::error_handler_t::replace);
    output << formatted.substr(0, 32768) << '\n';
    if (formatted.size() > 32768) output << "Formatted JSON display limited to 32 KiB; the original payload remains retained.\n";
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

string describe_fingerprint_packet(const FingerprintEvidence& evidence) {
    ostringstream output;
    output << "Evidence " << evidence.id << " | original received server packet | session " << evidence.first.session << '\n';
    output << fingerprint_signal_name(evidence.signal) << '=' << escaped_value(evidence.value) << " | observations=" << evidence.observations << '\n';
    describe_source(output, "first", evidence.first);
    if (evidence.observations > 1) describe_source(output, "last", evidence.last);
    output << "Sample belongs to the first observation; later observations may have different payloads.\n";
    const auto& payload = evidence.sample.payload;
    output << "Payload: " << payload.size() << " bytes | packet ID 0x" << hex << evidence.sample.identifier << dec << '\n';
    if (payload.size() > 128 * 1024) return output.str() + "Packet exceeds the 128 KiB evidence inspection limit.\n";
    PacketReader reader(payload);
    if (evidence.first.context.state == ProtocolState::Status) {
        const auto document = reader.read_string(128 * 1024);
        output << "Name: status_response\n";
        if (document && !reader.has_remaining_data()) { output << "Original Status JSON:\n"; describe_document(output, *document); }
        else output << "Malformed Status string envelope; inspect the original bytes.\n";
    } else if (evidence.first.context.state == ProtocolState::Configuration || evidence.first.context.state == ProtocolState::Play) {
        const auto channel = reader.read_string(512);
        output << "Name: custom_payload\n";
        if (channel) {
            const auto length = decode_varint(payload);
            const size_t offset = (**length).encoded_byte_count + channel->size();
            output << "Channel: " << escaped_value(*channel) << " | data: " << payload.size() - offset << " bytes\n";
            if (*channel == "minecraft:brand") {
                const auto brand = reader.read_string(512);
                if (brand && !reader.has_remaining_data() && valid_text(*brand)) output << "Brand: " << escaped_value(*brand) << '\n';
                else output << "Malformed brand data; only the outer channel was observed.\n";
            } else if (*channel == "minecraft:register") {
                const string registered(reinterpret_cast<const char*>(payload.data() + offset), payload.size() - offset);
                output << "NUL-separated channel data: " << escaped_value(registered).substr(0, 4096) << '\n';
                if (registered.size() > 512) output << "Use the collected channel evidence for validated registrations.\n";
            } else output << "Channel data remains opaque.\n";
        } else output << "Malformed channel envelope; inspect the original bytes.\n";
    } else output << "No fingerprint packet decoder for this state.\n";
    output << "Hex: ";
    for (size_t index = 0; index < min(payload.size(), size_t{256}); ++index) output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(payload[index]);
    if (payload.empty()) output << '-';
    if (payload.size() > 256) output << " ... (first 256 bytes; full original payload retained)";
    output << '\n';
    return output.str();
}

}
