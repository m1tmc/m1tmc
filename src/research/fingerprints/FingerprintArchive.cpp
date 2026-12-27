// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintArchive.hpp"

#include "codec/Hex.hpp"
#include "platform/Files.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_ARCHIVE_EVIDENCE = 128;
constexpr size_t MAXIMUM_ARCHIVE_PAYLOAD_BYTES = 1024 * 1024;
constexpr size_t MAXIMUM_EVIDENCE_VALUE_BYTES = 512;
constexpr size_t MAXIMUM_EVIDENCE_PACKET_BYTES = 128 * 1024;
constexpr int MAXIMUM_ARCHIVE_JSON_DEPTH = 16;
constexpr size_t MAXIMUM_ARCHIVE_STATE_CHARACTERS = 32;
constexpr size_t MAXIMUM_ARCHIVE_SIGNAL_CHARACTERS = 64;
constexpr size_t MAXIMUM_TARGET_CHARACTERS = 512;

constexpr size_t MAXIMUM_FILE_BYTES = 4 * 1024 * 1024;

void check(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

uint64_t unsigned_number(const json& value, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    check(value.is_number_integer() && (value.is_number_unsigned() || value.get<int64_t>() >= 0), "Expected a nonnegative integer.");
    const auto result = value.get<uint64_t>();
    check(result <= maximum, "Integer exceeds the server profile format limit.");

    return result;
}

int32_t protocol_number(const json& value) {
    check(value.is_number_integer(), "Protocol must be an integer.");

    if (value.is_number_unsigned()) {
        return static_cast<int32_t>(unsigned_number(value, std::numeric_limits<int32_t>::max()));
    }

    const auto result = value.get<int64_t>();
    check(result >= -1 && result <= std::numeric_limits<int32_t>::max(), "Protocol is outside its 32-bit range.");

    return static_cast<int32_t>(result);
}

const string& text_value(const json& value, size_t maximum) {
    check(value.is_string(), "Expected a string.");
    const auto& result = value.get_ref<const string&>();
    check(result.size() <= maximum, "String exceeds the server profile format limit.");

    return result;
}

string_view state_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Status:
            return "status";
        case ProtocolState::Configuration:
            return "configuration";
        case ProtocolState::Play:
            return "play";
        default:
            throw runtime_error("Server profile data source must be Status, Configuration or Play.");
    }
}

json source_json(const FingerprintSource& source) {
    json result;
    result["session"] = source.session;
    result["protocol"] = source.context.protocol_version;
    result["state"] = state_name(source.context.state);
    result["direction"] = source.context.direction == PacketDirection::ClientToServer ? "client_to_server" : "server_to_client";
    result["packet_id"] = source.packet_id;
    result["play_sequence"] = nullptr;

    if (source.play_sequence) {
        result["play_sequence"] = *source.play_sequence;
    }

    result["timestamp_unix_us"] = source.timestamp_unix_us;

    return result;
}

FingerprintSource read_source(const json& value, bool request = false) {
    FingerprintSource source;
    source.session = unsigned_number(value.at("session"));
    source.context.protocol_version = protocol_number(value.at("protocol"));
    const auto state = text_value(value.at("state"), MAXIMUM_ARCHIVE_STATE_CHARACTERS);
    check(state == "status" || state == "configuration" || state == "play", "Unknown server profile protocol state.");

    if (state == "status") {
        source.context.state = ProtocolState::Status;
    } else if (state == "configuration") {
        source.context.state = ProtocolState::Configuration;
    } else {
        source.context.state = ProtocolState::Play;
    }

    const string_view direction = request ? "client_to_server" : "server_to_client";
    check(text_value(value.at("direction"), direction.size()) == direction, "Server profile packet direction disagrees with its provenance role.");
    source.context.direction = request ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
    source.packet_id = static_cast<int32_t>(unsigned_number(value.at("packet_id"), std::numeric_limits<int32_t>::max()));

    if (!value.at("play_sequence").is_null()) {
        source.play_sequence = unsigned_number(value.at("play_sequence"));
    }

    source.timestamp_unix_us = static_cast<int64_t>(unsigned_number(value.at("timestamp_unix_us"), std::numeric_limits<int64_t>::max()));

    return source;
}

string payload_hex(const vector<byte>& payload) {
    string result;
    append_hex(result, payload);

    return result;
}

vector<byte> read_payload(const json& value) {
    const auto& text = text_value(value, MAXIMUM_EVIDENCE_PACKET_BYTES * 2);
    auto decoded = decode_hex(text, MAXIMUM_EVIDENCE_PACKET_BYTES);

    if (!decoded) {
        throw runtime_error(decoded.error());
    }

    return std::move(*decoded);
}

json packet_json(const MinecraftPacket& packet) {
    return {{"packet_id", packet.identifier}, {"payload_hex", payload_hex(packet.payload)}};
}

MinecraftPacket read_packet(const json& value) {
    MinecraftPacket packet;
    packet.identifier = static_cast<int32_t>(unsigned_number(value.at("packet_id"), std::numeric_limits<int32_t>::max()));
    packet.payload = read_payload(value.at("payload_hex"));

    return packet;
}

json stats_json(const FingerprintStats& stats) {
    return {
        {"evidence", stats.evidence},
        {"payload_bytes", stats.payload_bytes},
        {"relevant_packets", stats.relevant_packets},
        {"malformed_packets", stats.malformed_packets},
        {"skipped_packets", stats.skipped_packets},
        {"evicted_evidence", stats.evicted_evidence},
        {"rejected_signals", stats.rejected_signals},
        {"requests_observed", stats.requests_observed},
        {"requests_evicted", stats.requests_evicted},
        {"responses_unmatched", stats.responses_unmatched}
    };
}

FingerprintStats read_stats(const json& value) {
    FingerprintStats stats;
    stats.evidence = static_cast<size_t>(unsigned_number(value.at("evidence"), MAXIMUM_ARCHIVE_EVIDENCE));
    stats.payload_bytes = static_cast<size_t>(unsigned_number(value.at("payload_bytes"), MAXIMUM_ARCHIVE_PAYLOAD_BYTES));
    stats.relevant_packets = unsigned_number(value.at("relevant_packets"));
    stats.malformed_packets = unsigned_number(value.at("malformed_packets"));
    stats.skipped_packets = unsigned_number(value.at("skipped_packets"));
    stats.evicted_evidence = unsigned_number(value.at("evicted_evidence"));
    stats.rejected_signals = unsigned_number(value.at("rejected_signals"));

    if (value.contains("requests_observed")) {
        stats.requests_observed = unsigned_number(value.at("requests_observed"));
    }

    if (value.contains("requests_evicted")) {
        stats.requests_evicted = unsigned_number(value.at("requests_evicted"));
    }

    if (value.contains("responses_unmatched")) {
        stats.responses_unmatched = unsigned_number(value.at("responses_unmatched"));
    }

    return stats;
}

json finding_json(const FingerprintFinding& finding, uint64_t version) {
    json row;
    row["session"] = finding.session;
    row["kind"] = fingerprint_finding_kind_name(finding.kind);
    row["key"] = finding.key;
    row["value"] = finding.value;
    row["reason"] = finding.reason;
    row["confidence"] = nullptr;

    if (finding.confidence) {
        row["confidence"] = fingerprint_confidence_name(*finding.confidence);
    }

    row["evidence_ids"] = finding.evidence_ids;

    if (version >= 3 && !finding.signature_matches.empty()) {
        row["signature_matches"] = json::array();

        for (const auto& match : finding.signature_matches) {
            row["signature_matches"].push_back({
                {"signature", match.signature},
                {"signal", match.signal},
                {"value", match.value},
                {"source", match.source},
                {"evidence_ids", match.evidence_ids}
            });
        }
    }

    return row;
}

json report_json(const FingerprintSnapshot& snapshot, uint64_t version = 5) {
    FingerprintAnalysisLimits limits;
    limits.signatures = version >= 3;
    limits.contextual = version >= 4;

    const auto report = analyze_fingerprint(snapshot, limits);
    check(report.omitted_evidence == 0, "Supporting observations contain unsupported provenance.");

    json findings = json::array();

    for (const auto& finding : report.findings) {
        findings.push_back(finding_json(finding, version));
    }

    json result{
        {"analyzed_evidence", report.analyzed_evidence},
        {"omitted_evidence", report.omitted_evidence},
        {"findings", std::move(findings)}
    };

    if (version >= 2) {
        result["omitted_findings"] = report.omitted_findings;
    }

    if (version >= 3) {
        result["signature_catalog"] = report.signature_catalog;
    }

    return result;
}

void validate_provenance(const FingerprintEvidence& entry, uint64_t session) {
    const auto& first = entry.first;
    const auto& last = entry.last;

    check(
        first.session &&
        first.session == last.session &&
        (!session || first.session == session),
        "Evidence belongs to a different source session."
    );
    check(first.context.direction == PacketDirection::ServerToClient && last.context.direction == PacketDirection::ServerToClient, "Supporting observations must come from the server.");
    check(
        first.context.state == last.context.state &&
        first.context.protocol_version == last.context.protocol_version &&
        first.packet_id == last.packet_id &&
        first.packet_id == entry.sample.identifier,
        "Original packet does not match the recorded source."
    );
    check(first.context.protocol_version >= -1, "Protocol is outside its supported archive range.");
    check(first.timestamp_unix_us >= 0 && last.timestamp_unix_us >= 0, "Evidence timestamps must be nonnegative.");

    bool valid_sequence = !first.play_sequence && !last.play_sequence;

    if (first.context.state == ProtocolState::Play) {
        valid_sequence = first.play_sequence &&
            *first.play_sequence &&
            last.play_sequence &&
            *last.play_sequence >= *first.play_sequence;
    }

    check(valid_sequence, "Invalid Play sequence provenance.");
    check(entry.observations != 1 || (first.play_sequence == last.play_sequence && first.timestamp_unix_us == last.timestamp_unix_us), "A single observation must have the same first and last source details.");
}

void validate_sample(const FingerprintEvidence& entry) {
    FingerprintCollector validator;

    if (entry.request) {
        validator.record(entry.request->sample.payload, entry.request->source);
    }

    validator.record(entry.sample.payload, entry.first);
    const auto verified = validator.snapshot();
    const bool supported = std::ranges::any_of(verified.entries, [&](const FingerprintEvidence& sample) {
        return sample.signal == entry.signal &&
            sample.value == entry.value &&
            sample.request.has_value() == entry.request.has_value();
    });
    check(supported, "Evidence claim is not supported by its original packet sample.");
}

void validate_archive(const FingerprintArchive& archive) {
    const auto& snapshot = archive.snapshot;

    check(snapshot.enabled, "Server profile collection is disabled.");
    check(archive.target.size() <= MAXIMUM_TARGET_CHARACTERS && archive.saved_at_unix_us >= 0, "Invalid server profile archive metadata.");
    check(
        snapshot.entries.size() <= MAXIMUM_ARCHIVE_EVIDENCE &&
        snapshot.stats.evidence <= MAXIMUM_ARCHIVE_EVIDENCE &&
        snapshot.stats.evidence >= snapshot.entries.size(),
        "Invalid observation count."
    );
    check(snapshot.stats.payload_bytes <= MAXIMUM_ARCHIVE_PAYLOAD_BYTES, "Server profile sample budget exceeds 1 MiB.");
    check(!archive.session || !snapshot.entries.empty(), "No retained evidence matches the selected session.");

    std::set<uint64_t> ids;
    size_t bytes = 0;

    for (const auto& entry : snapshot.entries) {
        check(entry.id && entry.observations && ids.insert(entry.id).second, "Supporting observations IDs must be positive and unique.");
        check(
            !entry.value.empty() &&
            entry.value.size() <= MAXIMUM_EVIDENCE_VALUE_BYTES &&
            entry.sample.payload.size() <= MAXIMUM_EVIDENCE_PACKET_BYTES,
            "Evidence exceeds its value or packet limit."
        );
        validate_provenance(entry, archive.session);

        bytes += entry.sample.payload.size();

        if (entry.request) {
            check(completion_context(entry).has_value(), "Autocomplete request does not support its response context.");
            bytes += entry.request->sample.payload.size();
        }

        check(bytes <= snapshot.stats.payload_bytes, "Original samples exceed the recorded number of retained bytes.");
        validate_sample(entry);
    }
}

json evidence_json(const FingerprintEvidence& entry) {
    json row;
    row["id"] = entry.id;
    row["signal"] = fingerprint_signal_name(entry.signal);
    row["value"] = entry.value;
    row["observations"] = entry.observations;
    row["first"] = source_json(entry.first);
    row["last"] = source_json(entry.last);
    row["original"] = packet_json(entry.sample);

    if (entry.request) {
        row["request"] = {{"source", source_json(entry.request->source)}, {"original", packet_json(entry.request->sample)}};
    }

    return row;
}

FingerprintSignal read_signal(const json& value) {
    const auto name = text_value(value, MAXIMUM_ARCHIVE_SIGNAL_CHARACTERS);
    constexpr FingerprintSignal signals[]{
        FingerprintSignal::StatusVersion,
        FingerprintSignal::StatusProtocol,
        FingerprintSignal::SecureChat,
        FingerprintSignal::PayloadChannel,
        FingerprintSignal::ServerBrand,
        FingerprintSignal::RegisteredChannel,
        FingerprintSignal::CommandTree,
        FingerprintSignal::CommandSuggestion,
        FingerprintSignal::SystemMessage,
        FingerprintSignal::MenuTitle,
        FingerprintSignal::StatusPlayersOnline,
        FingerprintSignal::StatusPlayersMaximum
    };

    for (const auto signal : signals) {
        if (fingerprint_signal_name(signal) == name) {
            return signal;
        }
    }

    throw runtime_error("Unknown server profile signal.");
}

FingerprintEvidence read_evidence(const json& row, uint64_t analysis_version) {
    FingerprintEvidence entry;
    entry.id = unsigned_number(row.at("id"));
    entry.value = text_value(row.at("value"), MAXIMUM_EVIDENCE_VALUE_BYTES);
    entry.observations = unsigned_number(row.at("observations"));
    entry.signal = read_signal(row.at("signal"));

    const bool command = entry.signal == FingerprintSignal::CommandTree || entry.signal == FingerprintSignal::CommandSuggestion;
    check(analysis_version >= 2 || !command, "Command evidence requires analysis version 2.");

    const bool contextual = entry.signal == FingerprintSignal::SystemMessage || entry.signal == FingerprintSignal::MenuTitle || row.contains("request");
    check(analysis_version >= 4 || !contextual, "Gameplay and request context require analysis version 4.");

    const bool player_count = entry.signal == FingerprintSignal::StatusPlayersOnline || entry.signal == FingerprintSignal::StatusPlayersMaximum;
    check(analysis_version >= 5 || !player_count, "Reported player counts require analysis version 5.");

    entry.first = read_source(row.at("first"));
    entry.last = read_source(row.at("last"));
    entry.sample = read_packet(row.at("original"));

    if (row.contains("request")) {
        const auto& request = row.at("request");
        entry.request = FingerprintRequest{read_source(request.at("source"), true), read_packet(request.at("original"))};
    }

    if (entry.signal == FingerprintSignal::CommandTree) {
        entry.command_tree = std::make_shared<CommandEvidence>(decode_command_evidence(entry.sample, entry.first.context));
    }

    return entry;
}

json parse_document(string_view text) {
    std::array<size_t, MAXIMUM_ARCHIVE_JSON_DEPTH> object_keys{};

    return json::parse(text, [&](int depth, json::parse_event_t event, json& value) {
        if (event == json::parse_event_t::object_start || event == json::parse_event_t::array_start) {
            check(depth < MAXIMUM_ARCHIVE_JSON_DEPTH, "Server profile file exceeds 16 JSON nesting levels.");
        }

        if (event == json::parse_event_t::object_start) {
            object_keys[depth] = 0;
        } else if (event == json::parse_event_t::key) {
            ++object_keys[depth - 1];
        } else if (event == json::parse_event_t::object_end) {
            check(value.size() == object_keys[depth], "Duplicate JSON keys are not allowed.");
        }

        return true;
    });
}

}

vector<uint64_t> fingerprint_sessions(const FingerprintSnapshot& snapshot) {
    vector<uint64_t> sessions;

    for (const auto& entry : snapshot.entries) {
        sessions.push_back(entry.first.session);
    }

    std::ranges::sort(sessions);
    const auto duplicates = std::ranges::unique(sessions);
    sessions.erase(duplicates.begin(), duplicates.end());

    return sessions;
}

expected<FingerprintArchive, string> make_fingerprint_archive(const FingerprintSnapshot& snapshot, uint64_t session, string target) {
    FingerprintArchive archive;
    archive.snapshot = snapshot;
    archive.target = std::move(target);
    archive.session = session;
    archive.saved_at_unix_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

    if (session != 0) {
        std::erase_if(archive.snapshot.entries, [session](const FingerprintEvidence& entry) { return entry.first.session != session; });
    }

    try {
        validate_archive(archive);
        check(analyze_fingerprint(archive.snapshot).omitted_evidence == 0, "Supporting observations contain unsupported provenance.");

        return archive;
    } catch (const std::exception& error) {
        return unexpected(string(error.what()));
    }
}

expected<string, string> encode_fingerprint_archive(const FingerprintArchive& archive) {
    try {
        validate_archive(archive);

        json evidence = json::array();

        for (const auto& entry : archive.snapshot.entries) {
            evidence.push_back(evidence_json(entry));
        }

        json document{
            {"format", "m1tmc-fingerprint"},
            {"schema_version", 1},
            {"analysis_version", 5},
            {"saved_at_unix_us", archive.saved_at_unix_us},
            {"target", archive.target},
            {"session_scope", archive.session},
            {"collector_totals", stats_json(archive.snapshot.stats)},
            {"evidence", std::move(evidence)},
            {"report", report_json(archive.snapshot)}
        };

        auto result = document.dump(2, ' ', true) + '\n';
        check(result.size() <= MAXIMUM_FILE_BYTES, "Server profile export exceeds the 4 MiB file limit.");

        return result;
    } catch (const std::exception& error) {
        return unexpected(string("Cannot export server profile: ") + error.what());
    }
}

expected<FingerprintArchive, string> decode_fingerprint_archive(string_view text) {
    if (text.size() > MAXIMUM_FILE_BYTES) {
        return unexpected("Server profile file exceeds 4 MiB.");
    }

    if (text.find('\0') != string_view::npos) {
        return unexpected("Server profile file contains a null byte.");
    }

    try {
        const auto document = parse_document(text);
        const auto analysis_version = unsigned_number(document.at("analysis_version"));
        check(
            document.at("format") == "m1tmc-fingerprint" &&
            unsigned_number(document.at("schema_version")) == 1 &&
            analysis_version >= 1 &&
            analysis_version <= 5,
            "Unsupported server profile schema or analysis version."
        );

        FingerprintArchive archive;
        archive.snapshot.enabled = true;
        archive.target = text_value(document.at("target"), MAXIMUM_TARGET_CHARACTERS);
        archive.session = unsigned_number(document.at("session_scope"));
        archive.saved_at_unix_us = static_cast<int64_t>(unsigned_number(document.at("saved_at_unix_us"), std::numeric_limits<int64_t>::max()));
        archive.snapshot.stats = read_stats(document.at("collector_totals"));

        const auto& evidence = document.at("evidence");
        check(evidence.is_array() && evidence.size() <= MAXIMUM_ARCHIVE_EVIDENCE, "Server profile file contains too many evidence rows.");

        for (const auto& row : evidence) {
            archive.snapshot.entries.push_back(read_evidence(row, analysis_version));
        }

        validate_archive(archive);
        check(document.at("report") == report_json(archive.snapshot, analysis_version), "Saved findings do not match the original evidence and analysis version.");

        return archive;
    } catch (const json::exception&) {
        return unexpected("Invalid server profile. Choose a complete server profile file.");
    } catch (const std::exception& error) {
        return unexpected(string("Invalid server profile file: ") + error.what());
    }
}

expected<FingerprintArchive, string> load_fingerprint_archive(const path& file) {
    const auto text = read_bounded_file(file, MAXIMUM_FILE_BYTES, "Server profile path must be a readable regular file.");

    return text ? decode_fingerprint_archive(*text) : unexpected(text.error());
}

expected<void, string> save_fingerprint_archive(const path& file, const FingerprintArchive& archive) {
    const auto text = encode_fingerprint_archive(archive);

    if (!text) {
        return unexpected(text.error());
    }

    return save_new_file(file, *text, "Cannot create the server profile. Choose a new path in a writable folder. Existing files are never overwritten.");
}

}
