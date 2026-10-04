#include "capture/CaptureIndex.hpp"

#include <array>
#include <limits>
#include <map>
#include <utility>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::unexpected;

namespace {

constexpr std::array<string_view, 5> EVENTS{"play_packet_processed", "play_packet_injected", "play_packet_interception", "play_packet_delivery", "play_packet_interception_delivery"};

}

CaptureIndex::CaptureIndex(std::filesystem::path path, size_t maximum_records) : path(std::move(path)), maximum_records(maximum_records) {}

string_view CaptureIndex::event_name(unsigned int event) {
    return event < EVENTS.size() ? EVENTS[event] : "unknown";
}

expected<void, string> CaptureIndex::open() {
    records.clear(); session_ids.clear(); diagnostics.clear(); read_stats = {}; limit_reached = false;
    input.close(); input.clear();
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return unexpected("Capture path must be a regular file");
    input.open(path, std::ios::binary);
    if (!input) return unexpected("Cannot open capture file");
    std::map<string, size_t> sessions;
    read_stats = scan_capture(input, [&](const CaptureRecord& record, const CaptureRecordLocation& location) {
        if (records.size() >= maximum_records || (!sessions.contains(record.session) && sessions.size() >= 1024)) { limit_reached = true; return; }
        const auto [session, inserted] = sessions.emplace(record.session, session_ids.size());
        if (inserted) session_ids.push_back(record.session);
        CaptureIndexEntry entry;
        entry.location = location;
        entry.context = record.context;
        entry.sequence = record.sequence;
        entry.session = session->second;
        entry.identifier = record.original ? record.original->identifier : record.fields["packet_id"].get<int32_t>();
        const auto& payload = record.original ? record.original : record.replacement;
        if (payload) { entry.payload_size = payload->payload_size; entry.has_payload = payload->payload.has_value(); }
        if (record.result) entry.result_identifier = record.result->identifier;
        if (record.replacement) entry.replacement_identifier = record.replacement->identifier;
        for (unsigned int index = 0; index < EVENTS.size(); ++index) if (record.event == EVENTS[index]) entry.event = index;
        const auto observation = capture_observation(record);
        entry.outcome = observation.outcome;
        entry.written = observation.written;
        records.push_back(entry);
    }, [&](std::uint64_t line, string_view problem) {
        if (diagnostics.size() < 10) diagnostics.push_back("Line " + to_string(line) + ": " + string(problem));
    });
    if (read_stats.io_error) diagnostics.push_back("Read failed; the index is incomplete.");
    if (limit_reached) diagnostics.push_back("Index limit reached (250000 records / 1024 sessions); only indexed records are browsable. CLI inspection can scan all records.");
    return {};
}

expected<CaptureRecord, string> CaptureIndex::load(size_t index) {
    if (index >= records.size()) return unexpected("No record selected");
    const auto& location = records[index].location;
    if (location.length > CAPTURE_LINE_LIMIT + 1 || location.offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) return unexpected("Record offset or length is invalid");
    input.clear();
    input.seekg(static_cast<std::streamoff>(location.offset));
    string bytes(static_cast<size_t>(location.length), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!input || capture_fingerprint(bytes) != location.fingerprint) return unexpected("Capture changed or could not be read; close and reopen the browser");
    if (!bytes.empty() && bytes.back() == '\n') bytes.pop_back();
    return parse_capture_record(bytes);
}

}
