#include "control/FingerprintInspection.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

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
using std::vector;

namespace {

constexpr size_t MAXIMUM_JSON_DISPLAY_DEPTH = 32;
constexpr size_t MAXIMUM_JSON_DISPLAY_CHARACTERS = 32 * 1024;
constexpr size_t MAXIMUM_INSPECTED_EVIDENCE_BYTES = 128 * 1024;
constexpr size_t MAXIMUM_DISPLAYED_COMMAND_ENTRIES = 64;
constexpr size_t MAXIMUM_CHANNEL_CHARACTERS = 512;
constexpr size_t MAXIMUM_CHANNEL_DISPLAY_CHARACTERS = 4096;
constexpr size_t MAXIMUM_DISPLAYED_PAYLOAD_BYTES = 256;

string_view state_name(ProtocolState state) {
    if (state == ProtocolState::Status) {
        return "status";
    }
    if (state == ProtocolState::Configuration) {
        return "configuration";
    }
    return "play";
}

void describe_source(ostringstream& output, string_view label, const FingerprintSource& source) {
    output << "  " << label << ": session=" << source.session << " state=" << state_name(source.context.state) << (source.context.direction == PacketDirection::ClientToServer ? " c2s protocol=" : " s2c protocol=") << source.context.protocol_version;
    output << " id=0x" << hex << source.packet_id << dec << " timestamp_unix_us=" << source.timestamp_unix_us;
    if (source.play_sequence) {
        output << " play-sequence=" << *source.play_sequence;
    }
    output << '\n';
}

bool bounded_document(string_view text) {
    size_t depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (const char value : text) {
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (value == '\\') {
                escaped = true;
            } else if (value == '"') {
                quoted = false;
            }
        } else if (value == '"') {
            quoted = true;
        } else if (value == '{' || value == '[') {
            if (++depth > MAXIMUM_JSON_DISPLAY_DEPTH) {
                return false;
            }
        } else if ((value == '}' || value == ']') && depth) {
            --depth;
        }
    }
    return true;
}

string escaped_value(string_view text) {
    return json(text).dump(-1, ' ', true, json::error_handler_t::replace);
}

bool valid_text(string_view text) {
    try {
        static_cast<void>(json(text).dump());
        return true;
    } catch (const json::exception&) {
        return false;
    }
}

void describe_document(ostringstream& output, string_view text) {
    if (text.size() > MAXIMUM_JSON_DISPLAY_CHARACTERS) {
        output << "JSON display exceeds 32 KiB; the original payload remains retained.\n";
        return;
    }
    const auto document = bounded_document(text) ? json::parse(text, nullptr, false) : json(json::value_t::discarded);
    const auto formatted = document.is_discarded() ? escaped_value(text) : document.dump(2, ' ', true, json::error_handler_t::replace);
    output << formatted.substr(0, MAXIMUM_JSON_DISPLAY_CHARACTERS) << '\n';
    if (formatted.size() > MAXIMUM_JSON_DISPLAY_CHARACTERS) {
        output << "Formatted JSON display limited to 32 KiB; the original payload remains retained.\n";
    }
}

void describe_status_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    PacketReader reader(evidence.sample.payload);
    const auto document = reader.read_string(MAXIMUM_INSPECTED_EVIDENCE_BYTES);
    output << "Name: status_response\n";
    if (document && !reader.has_remaining_data()) {
        output << "Original Status JSON:\n";
        describe_document(output, *document);
    } else {
        output << "Malformed Status string envelope; inspect the original bytes.\n";
    }
}

void describe_command_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    const bool tree = evidence.sample.identifier == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER;
    output << "Name: " << (tree ? "declare_commands" : "tab_complete") << '\n';
    const auto decoded = decode_command_evidence(evidence.sample, evidence.first.context);
    if (decoded.status != CommandEvidenceStatus::Complete) {
        output << "Command inspection unavailable: " << escaped_value(decoded.message) << '\n';
        return;
    }
    if (tree) {
        output << "Nodes: " << decoded.nodes << " | root index: " << decoded.root_index << " | root commands: " << decoded.roots.size() << '\n';
        output << "Advertised root literals; execution and plugin ownership are unverified.\n";
        for (size_t index = 0; index < min(decoded.roots.size(), MAXIMUM_DISPLAYED_COMMAND_ENTRIES); ++index) {
            output << "  /" << escaped_value(decoded.roots[index]) << '\n';
        }
        if (decoded.roots.size() > MAXIMUM_DISPLAYED_COMMAND_ENTRIES) {
            output << "First 64 roots displayed; use command.root findings or the retained original packet.\n";
        }
        return;
    }
    output << "Transaction: " << decoded.transaction_id << " | replacement start: " << decoded.start << " | length: " << decoded.length << '\n';
    if (evidence.request) {
        output << "Replacement ranges use UTF-16 positions in the first matched input. Tooltips remain in the original payload.\n";
    } else {
        output << "Input context is undetermined; suggestions may be commands, arguments or player names. Tooltips remain in the original payload.\n";
    }
    for (size_t index = 0; index < min(decoded.suggestions.size(), MAXIMUM_DISPLAYED_COMMAND_ENTRIES); ++index) {
        output << "  " << escaped_value(decoded.suggestions[index]) << '\n';
    }
    if (decoded.suggestions.size() > MAXIMUM_DISPLAYED_COMMAND_ENTRIES) {
        output << "First 64 suggestions displayed; the complete original packet remains retained.\n";
    }
}

void describe_gameplay_packet(ostringstream& output, const FingerprintEvidence& evidence) {
    output << "Name: " << (evidence.signal == FingerprintSignal::SystemMessage ? "system_chat" : "open_window") << '\n';
    const auto value = fingerprint_gameplay_value(evidence.sample, evidence.first.context, evidence.signal);
    if (value) {
        output << "Component text: " << escaped_value(*value) << '\n';
    }
    output << "Literal text and untranslated keys; hover/click metadata is not included in this observation.\n";
    output << describe_packet_structure(decode_packet_structure(evidence.sample, evidence.first.context), evidence.sample.payload.size());
}

void describe_custom_payload(ostringstream& output, const FingerprintEvidence& evidence) {
    const auto& payload = evidence.sample.payload;
    PacketReader reader(payload);
    const auto channel = reader.read_string(MAXIMUM_CHANNEL_CHARACTERS);
    output << "Name: custom_payload\n";
    if (!channel) {
        output << "Malformed channel envelope; inspect the original bytes.\n";
        return;
    }
    const auto length = decode_varint(payload);
    const size_t offset = (**length).encoded_byte_count + channel->size();
    output << "Channel: " << escaped_value(*channel) << " | data: " << payload.size() - offset << " bytes\n";
    if (*channel == "minecraft:brand") {
        const auto brand = reader.read_string(MAXIMUM_CHANNEL_CHARACTERS);
        if (brand && !reader.has_remaining_data() && valid_text(*brand)) {
            output << "Brand: " << escaped_value(*brand) << '\n';
        } else {
            output << "Malformed brand data; only the outer channel was observed.\n";
        }
    } else if (*channel == "minecraft:register") {
        const string registered(reinterpret_cast<const char*>(payload.data() + offset), payload.size() - offset);
        output << "NUL-separated channel data: " << escaped_value(registered).substr(0, MAXIMUM_CHANNEL_DISPLAY_CHARACTERS) << '\n';
        if (registered.size() > MAXIMUM_CHANNEL_CHARACTERS) {
            output << "Use the collected channel evidence for validated registrations.\n";
        }
    } else {
        output << "Channel data remains opaque.\n";
    }
}

void describe_request(ostringstream& output, const FingerprintEvidence& evidence) {
    if (!evidence.request) {
        return;
    }
    const auto context = completion_context(evidence);
    if (!context) {
        output << "Retained request context failed validation; no completion classification is available.\n";
        return;
    }
    describe_source(output, "first matched request", evidence.request->source);
    output << "Input: " << escaped_value(context->input) << " | replacement target: " << completion_target_name(context->target) << '\n';
    output << "Request payload: " << evidence.request->sample.payload.size() << " bytes, retained separately from the original server response.\n";
}

void describe_payload_hex(ostringstream& output, const vector<std::byte>& payload) {
    output << "Hex: ";
    for (size_t index = 0; index < min(payload.size(), MAXIMUM_DISPLAYED_PAYLOAD_BYTES); ++index) {
        output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(payload[index]);
    }
    if (payload.empty()) {
        output << '-';
    }
    if (payload.size() > MAXIMUM_DISPLAYED_PAYLOAD_BYTES) {
        output << " ... (first 256 bytes; full original payload retained)";
    }
    output << '\n';
}

}

string describe_fingerprint(const FingerprintSnapshot& snapshot) {
    if (!snapshot.enabled) {
        return "Fingerprint collection is disabled. Start with --tui on before connecting.";
    }
    ostringstream output;
    output << "Passive server evidence; advertised values, observed channels and commands are not verified plugin identities or versions.\n";
    output << snapshot.entries.size() << " matching rows; " << snapshot.stats.evidence << " retained, " << snapshot.stats.payload_bytes << " sample payload bytes, " << snapshot.stats.evicted_evidence << " evicted.\n";
    output << "Relevant packets=" << snapshot.stats.relevant_packets << " malformed=" << snapshot.stats.malformed_packets << " skipped=" << snapshot.stats.skipped_packets << " rejected signals=" << snapshot.stats.rejected_signals << " (collector totals).\n";
    output << "Autocomplete requests=" << snapshot.stats.requests_observed << " expired/evicted=" << snapshot.stats.requests_evicted << " unmatched replies=" << snapshot.stats.responses_unmatched << ". Request samples count toward the retained byte budget.\n";
    for (const auto& entry : snapshot.entries) {
        output << entry.id << ' ' << fingerprint_signal_name(entry.signal) << '=' << json(entry.value).dump() << " observations=" << entry.observations << '\n';
        describe_source(output, "first", entry.first);
        if (entry.observations > 1) {
            describe_source(output, "last", entry.last);
        }
        if (entry.request) {
            describe_source(output, "first matched request", entry.request->source);
        }
    }
    if (snapshot.entries.empty()) {
        output << "No retained evidence matches. Status evidence requires a server-list ping through this proxy.\n";
    }
    return output.str();
}

string describe_fingerprint_report(const FingerprintReport& report) {
    if (!report.enabled) {
        return "Fingerprint collection is disabled. Start with --tui on before connecting.";
    }
    ostringstream output;
    output << "Passive fingerprint findings; confidence describes inference strength, not verified installation.\n";
    if (!report.signature_catalog.empty()) {
        output << "Signature catalog: " << report.signature_catalog << ". Exact matches only; repeats do not raise confidence. No plugin versions or vulnerabilities are inferred.\n";
    }
    output << report.findings.size() << " findings from " << report.analyzed_evidence << " evidence rows. Exact plugin inventory and versions are undetermined.\n";
    output << "Collector totals: relevant=" << report.stats.relevant_packets << " malformed=" << report.stats.malformed_packets << " skipped=" << report.stats.skipped_packets << " evicted=" << report.stats.evicted_evidence << " rejected signals=" << report.stats.rejected_signals << ".\n";
    output << "Autocomplete requests=" << report.stats.requests_observed << " expired/evicted=" << report.stats.requests_evicted << " unmatched replies=" << report.stats.responses_unmatched << ".\n";
    if (report.omitted_evidence || report.omitted_findings || report.stats.malformed_packets || report.stats.skipped_packets || report.stats.evicted_evidence || report.stats.rejected_signals) {
        output << "Evidence coverage is partial; analysis omitted " << report.omitted_evidence << " rows and " << report.omitted_findings << " findings. Collector totals cover all sessions; absent evidence does not prove absence of software.\n";
    }
    for (const auto& finding : report.findings) {
        output << "session=" << finding.session << ' ' << fingerprint_finding_kind_name(finding.kind) << ' ' << finding.key << '=' << json(finding.value).dump();
        if (finding.confidence) {
            output << " confidence=" << fingerprint_confidence_name(*finding.confidence);
        }
        output << " evidence=";
        for (size_t index = 0; index < finding.evidence_ids.size(); ++index) {
            output << (index ? "," : "") << finding.evidence_ids[index];
        }
        output << '\n' << "  " << finding.reason << '\n';
        for (const auto& match : finding.signature_matches) {
            output << "  Signature " << match.signature << ": " << match.signal << '=' << escaped_value(match.value) << " evidence=";
            for (size_t index = 0; index < match.evidence_ids.size(); ++index) {
                output << (index ? "," : "") << match.evidence_ids[index];
            }
            output << '\n' << "  Reference: " << match.source << '\n';
        }
    }
    if (report.findings.empty()) {
        output << "No retained evidence matches. Status evidence requires a server-list ping through this proxy.\n";
    }
    output << "Use fingerprint-evidence [session] for the original claims and packet provenance.\n";
    return output.str();
}

string describe_fingerprint_packet(const FingerprintEvidence& evidence) {
    ostringstream output;
    output << "Evidence " << evidence.id << " | original received server packet | session " << evidence.first.session << '\n';
    output << fingerprint_signal_name(evidence.signal) << '=' << escaped_value(evidence.value) << " | observations=" << evidence.observations << '\n';
    describe_source(output, "first", evidence.first);
    if (evidence.observations > 1) {
        describe_source(output, "last", evidence.last);
    }
    describe_request(output, evidence);
    output << "Sample belongs to the first observation; later observations may have different payloads.\n";
    const auto& payload = evidence.sample.payload;
    output << "Payload: " << payload.size() << " bytes | packet ID 0x" << hex << evidence.sample.identifier << dec << '\n';
    if (payload.size() > MAXIMUM_INSPECTED_EVIDENCE_BYTES) {
        return output.str() + "Packet exceeds the 128 KiB evidence inspection limit.\n";
    }
    const auto state = evidence.first.context.state;
    const bool commands = evidence.sample.identifier == v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER ||
        evidence.sample.identifier == v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    if (state == ProtocolState::Status) {
        describe_status_packet(output, evidence);
    } else if (state == ProtocolState::Play && commands) {
        describe_command_packet(output, evidence);
    } else if (evidence.signal == FingerprintSignal::SystemMessage || evidence.signal == FingerprintSignal::MenuTitle) {
        describe_gameplay_packet(output, evidence);
    } else if (state == ProtocolState::Configuration || state == ProtocolState::Play) {
        describe_custom_payload(output, evidence);
    } else {
        output << "No fingerprint packet decoder for this state.\n";
    }
    describe_payload_hex(output, payload);
    return output.str();
}

}
