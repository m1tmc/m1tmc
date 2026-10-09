#include "research/FingerprintArchive.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::filesystem::path;
using std::int32_t;
using std::int64_t;
using std::move;
using std::nullopt;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_integer;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_FILE_BYTES = 4 * 1024 * 1024;

void check(bool condition, string_view message) {
    if (!condition) throw runtime_error(string(message));
}

uint64_t unsigned_number(const json& value, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    check(value.is_number_integer() && (value.is_number_unsigned() || value.get<int64_t>() >= 0), "Expected a nonnegative integer.");
    const auto result = value.get<uint64_t>();
    check(result <= maximum, "Integer exceeds the fingerprint format limit.");
    return result;
}

int32_t protocol_number(const json& value) {
    check(value.is_number_integer(), "Protocol must be an integer.");
    if (value.is_number_unsigned()) return static_cast<int32_t>(unsigned_number(value, std::numeric_limits<int32_t>::max()));
    const auto result = value.get<int64_t>();
    check(result >= -1 && result <= std::numeric_limits<int32_t>::max(), "Protocol is outside its 32-bit range.");
    return static_cast<int32_t>(result);
}

string text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected a string.");
    auto result = value.get<string>();
    check(result.size() <= maximum, "String exceeds the fingerprint format limit.");
    return result;
}

string_view state_name(ProtocolState state) {
    if (state == ProtocolState::Status) return "status";
    if (state == ProtocolState::Configuration) return "configuration";
    if (state == ProtocolState::Play) return "play";
    throw runtime_error("Fingerprint provenance must be Status, Configuration or Play.");
}

json source_json(const FingerprintSource& source) {
    return {{"session", source.session}, {"protocol", source.context.protocol_version}, {"state", state_name(source.context.state)}, {"direction", source.context.direction == PacketDirection::ClientToServer ? "client_to_server" : "server_to_client"}, {"packet_id", source.packet_id}, {"play_sequence", source.play_sequence ? json(*source.play_sequence) : json(nullptr)}, {"timestamp_unix_us", source.timestamp_unix_us}};
}

FingerprintSource read_source(const json& value, bool request = false) {
    FingerprintSource source;
    source.session = unsigned_number(value.at("session"));
    source.context.protocol_version = protocol_number(value.at("protocol"));
    const auto state = text_value(value.at("state"), 32);
    check(state == "status" || state == "configuration" || state == "play", "Unknown fingerprint protocol state.");
    source.context.state = state == "status" ? ProtocolState::Status : state == "configuration" ? ProtocolState::Configuration : ProtocolState::Play;
    check(value.at("direction") == (request ? "client_to_server" : "server_to_client"), "Fingerprint packet direction disagrees with its provenance role.");
    source.context.direction = request ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
    source.packet_id = static_cast<int32_t>(unsigned_number(value.at("packet_id"), std::numeric_limits<int32_t>::max()));
    if (!value.at("play_sequence").is_null()) source.play_sequence = unsigned_number(value.at("play_sequence"));
    source.timestamp_unix_us = static_cast<int64_t>(unsigned_number(value.at("timestamp_unix_us"), std::numeric_limits<int64_t>::max()));
    return source;
}

string payload_hex(const vector<byte>& payload) {
    constexpr string_view digits = "0123456789abcdef";
    string result;
    result.reserve(payload.size() * 2);
    for (const auto value : payload) { const auto number = to_integer<unsigned char>(value); result += digits[number >> 4]; result += digits[number & 15]; }
    return result;
}

vector<byte> read_payload(const json& value) {
    const auto text = text_value(value, 256 * 1024);
    check(text.size() % 2 == 0, "Original payload must contain complete hexadecimal byte pairs.");
    auto digit = [](char character) -> int { return character >= '0' && character <= '9' ? character - '0' : character >= 'a' && character <= 'f' ? character - 'a' + 10 : character >= 'A' && character <= 'F' ? character - 'A' + 10 : -1; };
    vector<byte> result;
    result.reserve(text.size() / 2);
    for (size_t index = 0; index < text.size(); index += 2) {
        const int high = digit(text[index]), low = digit(text[index + 1]);
        check(high >= 0 && low >= 0, "Original payload contains an invalid hexadecimal byte.");
        result.push_back(static_cast<byte>((high << 4) | low));
    }
    return result;
}

json stats_json(const FingerprintStats& stats) {
    return {{"evidence", stats.evidence}, {"payload_bytes", stats.payload_bytes}, {"relevant_packets", stats.relevant_packets}, {"malformed_packets", stats.malformed_packets}, {"skipped_packets", stats.skipped_packets}, {"evicted_evidence", stats.evicted_evidence}, {"rejected_signals", stats.rejected_signals}, {"requests_observed", stats.requests_observed}, {"requests_evicted", stats.requests_evicted}, {"responses_unmatched", stats.responses_unmatched}};
}

FingerprintStats read_stats(const json& value) {
    FingerprintStats stats{static_cast<size_t>(unsigned_number(value.at("evidence"), 128)), static_cast<size_t>(unsigned_number(value.at("payload_bytes"), 1024 * 1024)), unsigned_number(value.at("relevant_packets")), unsigned_number(value.at("malformed_packets")), unsigned_number(value.at("skipped_packets")), unsigned_number(value.at("evicted_evidence")), unsigned_number(value.at("rejected_signals"))};
    if (value.contains("requests_observed")) stats.requests_observed = unsigned_number(value.at("requests_observed"));
    if (value.contains("requests_evicted")) stats.requests_evicted = unsigned_number(value.at("requests_evicted"));
    if (value.contains("responses_unmatched")) stats.responses_unmatched = unsigned_number(value.at("responses_unmatched"));
    return stats;
}

json report_json(const FingerprintSnapshot& snapshot, uint64_t version = 4) {
    FingerprintAnalysisLimits limits;
    limits.signatures = version >= 3;
    limits.contextual = version >= 4;
    const auto report = analyze_fingerprint(snapshot, limits);
    json findings = json::array();
    for (const auto& finding : report.findings) {
        json row{{"session", finding.session}, {"kind", fingerprint_finding_kind_name(finding.kind)}, {"key", finding.key}, {"value", finding.value}, {"reason", finding.reason}, {"confidence", finding.confidence ? json(fingerprint_confidence_name(*finding.confidence)) : json(nullptr)}, {"evidence_ids", finding.evidence_ids}};
        if (version >= 3 && !finding.signature_matches.empty()) {
            row["signature_matches"] = json::array();
            for (const auto& match : finding.signature_matches) row["signature_matches"].push_back({{"signature", match.signature}, {"signal", match.signal}, {"value", match.value}, {"source", match.source}, {"evidence_ids", match.evidence_ids}});
        }
        findings.push_back(move(row));
    }
    json result{{"analyzed_evidence", report.analyzed_evidence}, {"omitted_evidence", report.omitted_evidence}, {"findings", move(findings)}};
    if (version >= 2) result["omitted_findings"] = report.omitted_findings;
    if (version >= 3) result["signature_catalog"] = report.signature_catalog;
    return result;
}

void validate(const FingerprintArchive& archive) {
    const auto& snapshot = archive.snapshot;
    check(snapshot.enabled, "Fingerprint collection is disabled.");
    check(archive.target.size() <= 512 && archive.saved_at_unix_us >= 0, "Invalid fingerprint archive metadata.");
    check(snapshot.entries.size() <= 128 && snapshot.stats.evidence <= 128 && snapshot.stats.evidence >= snapshot.entries.size(), "Invalid fingerprint evidence count.");
    check(snapshot.stats.payload_bytes <= 1024 * 1024, "Fingerprint sample budget exceeds 1 MiB.");
    check(!archive.session || !snapshot.entries.empty(), "No retained evidence matches the selected session.");
    std::set<uint64_t> ids;
    size_t bytes = 0;
    for (const auto& entry : snapshot.entries) {
        check(entry.id && entry.observations && ids.insert(entry.id).second, "Fingerprint evidence IDs must be positive and unique.");
        check(!entry.value.empty() && entry.value.size() <= 512 && entry.sample.payload.size() <= 128 * 1024, "Evidence exceeds its value or packet limit.");
        const auto& first = entry.first;
        const auto& last = entry.last;
        check(first.session && first.session == last.session && (!archive.session || first.session == archive.session), "Evidence belongs to a different source session.");
        check(first.context.direction == PacketDirection::ServerToClient && last.context.direction == PacketDirection::ServerToClient, "Fingerprint evidence must come from the server.");
        check(first.context.state == last.context.state && first.context.protocol_version == last.context.protocol_version && first.packet_id == last.packet_id && first.packet_id == entry.sample.identifier, "Original packet and evidence provenance disagree.");
        check(first.context.protocol_version >= -1, "Protocol is outside its supported archive range.");
        check(first.timestamp_unix_us >= 0 && last.timestamp_unix_us >= 0, "Evidence timestamps must be nonnegative.");
        const bool play = first.context.state == ProtocolState::Play;
        check(play ? first.play_sequence && *first.play_sequence && last.play_sequence && *last.play_sequence >= *first.play_sequence : !first.play_sequence && !last.play_sequence, "Invalid Play sequence provenance.");
        check(entry.observations != 1 || source_json(first) == source_json(last), "A single observation must have identical first and last provenance.");
        bytes += entry.sample.payload.size();
        if (entry.request) {
            check(completion_context(entry).has_value(), "Autocomplete request does not support its response context.");
            bytes += entry.request->sample.payload.size();
        }
        check(bytes <= snapshot.stats.payload_bytes, "Original samples exceed the recorded retained byte count.");
        FingerprintCollector validator;
        if (entry.request) validator.record(entry.request->sample.payload, entry.request->source);
        validator.record(entry.sample.payload, first);
        const auto verified = validator.snapshot();
        check(std::ranges::any_of(verified.entries, [&](const auto& sample) { return sample.signal == entry.signal && sample.value == entry.value && sample.request.has_value() == entry.request.has_value(); }), "Evidence claim is not supported by its original packet sample.");
    }
    check(analyze_fingerprint(snapshot).omitted_evidence == 0, "Fingerprint evidence contains unsupported provenance.");
}

bool bounded_json(string_view text) {
    size_t depth = 0;
    bool quoted = false, escaped = false;
    for (const char value : text) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (value == '\\') escaped = true;
            else if (value == '"') quoted = false;
        } else if (value == '"') quoted = true;
        else if (value == '{' || value == '[') { if (++depth > 16) return false; }
        else if ((value == '}' || value == ']') && depth) --depth;
    }
    return true;
}

}

vector<uint64_t> fingerprint_sessions(const FingerprintSnapshot& snapshot) {
    vector<uint64_t> sessions;
    for (const auto& entry : snapshot.entries) sessions.push_back(entry.first.session);
    std::ranges::sort(sessions);
    const auto duplicate = std::ranges::unique(sessions);
    sessions.erase(duplicate.begin(), duplicate.end());
    return sessions;
}

expected<FingerprintArchive, string> make_fingerprint_archive(const FingerprintSnapshot& snapshot, uint64_t session, string target) {
    FingerprintArchive archive{snapshot, move(target), session, std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count()};
    if (session) std::erase_if(archive.snapshot.entries, [&](const auto& entry) { return entry.first.session != session; });
    try { validate(archive); return archive; }
    catch (const std::exception& error) { return unexpected(string(error.what())); }
}

expected<string, string> encode_fingerprint_archive(const FingerprintArchive& archive) {
    try {
        validate(archive);
        json evidence = json::array();
        for (const auto& entry : archive.snapshot.entries) {
            json row{{"id", entry.id}, {"signal", fingerprint_signal_name(entry.signal)}, {"value", entry.value}, {"observations", entry.observations}, {"first", source_json(entry.first)}, {"last", source_json(entry.last)}, {"original", {{"packet_id", entry.sample.identifier}, {"payload_hex", payload_hex(entry.sample.payload)}}}};
            if (entry.request) row["request"] = {{"source", source_json(entry.request->source)}, {"original", {{"packet_id", entry.request->sample.identifier}, {"payload_hex", payload_hex(entry.request->sample.payload)}}}};
            evidence.push_back(move(row));
        }
        json document{{"format", "m1tmc-fingerprint"}, {"schema_version", 1}, {"analysis_version", 4}, {"saved_at_unix_us", archive.saved_at_unix_us}, {"target", archive.target}, {"session_scope", archive.session}, {"collector_totals", stats_json(archive.snapshot.stats)}, {"evidence", move(evidence)}, {"report", report_json(archive.snapshot)}};
        auto result = document.dump(2, ' ', true) + '\n';
        check(result.size() <= MAXIMUM_FILE_BYTES, "Fingerprint export exceeds the 4 MiB file limit.");
        return result;
    } catch (const std::exception& error) { return unexpected(string("Cannot export fingerprint: ") + error.what()); }
}

expected<FingerprintArchive, string> decode_fingerprint_archive(string_view text) {
    if (text.size() > MAXIMUM_FILE_BYTES || !bounded_json(text)) return unexpected("Fingerprint file exceeds 4 MiB or 16 JSON nesting levels.");
    try {
        vector<std::set<string>> keys;
        bool duplicate = false;
        const auto document = json::parse(text, [&](int, json::parse_event_t event, json& value) {
            if (event == json::parse_event_t::object_start) keys.emplace_back();
            else if (event == json::parse_event_t::object_end) keys.pop_back();
            else if (event == json::parse_event_t::key && !keys.back().insert(value.get<string>()).second) duplicate = true;
            return true;
        });
        check(!duplicate, "Duplicate JSON keys are not allowed.");
        const auto analysis_version = unsigned_number(document.at("analysis_version"));
        check(document.at("format") == "m1tmc-fingerprint" && unsigned_number(document.at("schema_version")) == 1 && analysis_version >= 1 && analysis_version <= 4, "Unsupported fingerprint schema or analysis version.");
        FingerprintArchive archive;
        archive.snapshot.enabled = true;
        archive.target = text_value(document.at("target"), 512);
        archive.session = unsigned_number(document.at("session_scope"));
        archive.saved_at_unix_us = static_cast<int64_t>(unsigned_number(document.at("saved_at_unix_us"), std::numeric_limits<int64_t>::max()));
        archive.snapshot.stats = read_stats(document.at("collector_totals"));
        const auto& evidence = document.at("evidence");
        check(evidence.is_array() && evidence.size() <= 128, "Fingerprint file contains too many evidence rows.");
        for (const auto& row : evidence) {
            FingerprintEvidence entry;
            entry.id = unsigned_number(row.at("id"));
            entry.value = text_value(row.at("value"), 512);
            entry.observations = unsigned_number(row.at("observations"));
            const auto name = text_value(row.at("signal"), 64);
            bool recognized = false;
            for (const auto signal : {FingerprintSignal::StatusVersion, FingerprintSignal::StatusProtocol, FingerprintSignal::SecureChat, FingerprintSignal::PayloadChannel, FingerprintSignal::ServerBrand, FingerprintSignal::RegisteredChannel, FingerprintSignal::CommandTree, FingerprintSignal::CommandSuggestion, FingerprintSignal::SystemMessage, FingerprintSignal::MenuTitle}) if (fingerprint_signal_name(signal) == name) { entry.signal = signal; recognized = true; break; }
            check(recognized, "Unknown fingerprint signal.");
            check(analysis_version >= 2 || (entry.signal != FingerprintSignal::CommandTree && entry.signal != FingerprintSignal::CommandSuggestion), "Command evidence requires analysis version 2.");
            check(analysis_version >= 4 || (entry.signal != FingerprintSignal::SystemMessage && entry.signal != FingerprintSignal::MenuTitle && !row.contains("request")), "Gameplay and request context require analysis version 4.");
            entry.first = read_source(row.at("first"));
            entry.last = read_source(row.at("last"));
            entry.sample = {static_cast<int32_t>(unsigned_number(row.at("original").at("packet_id"), std::numeric_limits<int32_t>::max())), read_payload(row.at("original").at("payload_hex"))};
            if (row.contains("request")) {
                const auto& request = row.at("request");
                entry.request = FingerprintRequest{read_source(request.at("source"), true), {static_cast<int32_t>(unsigned_number(request.at("original").at("packet_id"), std::numeric_limits<int32_t>::max())), read_payload(request.at("original").at("payload_hex"))}};
            }
            if (entry.signal == FingerprintSignal::CommandTree) entry.command_tree = std::make_shared<CommandEvidence>(decode_command_evidence(entry.sample, entry.first.context));
            archive.snapshot.entries.push_back(move(entry));
        }
        validate(archive);
        check(document.at("report") == report_json(archive.snapshot, analysis_version), "Saved findings do not match the original evidence and analysis version.");
        return archive;
    } catch (const std::exception& error) { return unexpected(string("Invalid fingerprint file: ") + error.what()); }
}

expected<FingerprintArchive, string> load_fingerprint_archive(const path& file) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) return unexpected("Fingerprint path must be a readable regular file.");
    std::ifstream input(file, std::ios::binary);
    if (!input) return unexpected("Cannot open fingerprint file.");
    string text;
    std::array<char, 8192> buffer{};
    while (input) {
        input.read(buffer.data(), buffer.size());
        const auto count = static_cast<size_t>(input.gcount());
        if (count > MAXIMUM_FILE_BYTES - text.size()) return unexpected("Fingerprint file exceeds 4 MiB.");
        text.append(buffer.data(), count);
    }
    if (!input.eof()) return unexpected("Could not read the complete fingerprint file.");
    return decode_fingerprint_archive(text);
}

expected<void, string> save_fingerprint_archive(const path& file, const FingerprintArchive& archive) {
    const auto text = encode_fingerprint_archive(archive);
    if (!text) return unexpected(text.error());
    std::ofstream output(file, std::ios::out | std::ios::binary | std::ios::noreplace);
    if (!output) return unexpected("Cannot create fingerprint file; choose a writable new path. Existing files are never overwritten.");
    output.write(text->data(), static_cast<std::streamsize>(text->size()));
    output.close();
    if (output.fail()) { std::error_code error; std::filesystem::remove(file, error); return unexpected("Could not write the complete fingerprint file."); }
    return {};
}

}
