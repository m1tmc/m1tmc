// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureIndex.hpp"

#include <array>
#include <limits>
#include <map>
#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr std::array<string_view, 5> event_names{
    "play_packet_processed",
    "play_packet_injected",
    "play_packet_interception",
    "play_packet_delivery",
    "play_packet_interception_delivery"
};

CaptureIndexEntry make_index_entry(const CaptureRecord& record, const CaptureRecordLocation& location, size_t session) {
    CaptureIndexEntry entry;
    entry.location = location;
    entry.context = record.context;
    entry.sequence = record.sequence;
    entry.timestamp_unix_us = record.fields.at("timestamp_unix_us").get<uint64_t>();
    entry.session = session;

    const CaptureObservation observation = capture_observation(record);
    entry.identifier = observation.identifier;
    entry.event = observation.event;
    entry.outcome = observation.outcome;
    entry.written = observation.written;
    entry.payload_size = observation.payload_size;
    entry.has_payload = observation.has_payload;

    const auto& packet = record.original ? record.original : record.replacement;

    if (packet && packet->identifier == entry.identifier) {
        const auto& fields = record.fields.at(record.original ? "original" : "replacement");
        const auto name = fields.find("name");

        if (name != fields.end() &&
            name->is_string() &&
            name->get_ref<const string&>().size() <= 1024) {
            entry.name = name->get<string>();
        }
    }

    if (record.result) {
        entry.result_identifier = record.result->identifier;
    }

    if (record.replacement) {
        entry.replacement_identifier = record.replacement->identifier;
        entry.payload_size = record.replacement->payload_size;
        entry.has_payload = record.replacement->payload.has_value();
    }

    return entry;
}

expected<CaptureRecord, string> load_indexed_record(std::istream& input, const CaptureIndexEntry& entry) {
    const auto& location = entry.location;

    if (location.length > CAPTURE_LINE_LIMIT + 1 ||
        location.offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return unexpected("Record offset or length is invalid");
    }

    input.clear();
    input.seekg(static_cast<std::streamoff>(location.offset));

    string bytes(static_cast<size_t>(location.length), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));

    if (!input || capture_fingerprint(bytes) != location.fingerprint) {
        return unexpected("Capture changed or could not be read; reload it before browsing further.");
    }

    if (!bytes.empty() && bytes.back() == '\n') {
        bytes.pop_back();
    }

    return parse_capture_record(bytes);
}

}

CaptureIndex::CaptureIndex(std::filesystem::path path, size_t maximum_records) : path(move(path)), maximum_records(maximum_records) {
}

expected<void, string> CaptureIndex::open(std::stop_token cancellation) {
    records.clear();
    session_ids.clear();
    diagnostics.clear();
    read_stats = {};
    limit_reached = false;
    input.close();
    input.clear();

    std::error_code error;
    const auto status = std::filesystem::status(path, error);

    if (error == std::errc::no_such_file_or_directory || status.type() == std::filesystem::file_type::not_found) {
        return unexpected("Capture file was not found. Check the path and try again.");
    }

    if (error) {
        return unexpected("Cannot inspect capture file: " + error.message());
    }

    if (std::filesystem::is_directory(status)) {
        return unexpected("Capture path is a directory. Choose a JSONL file.");
    }

    if (!std::filesystem::is_regular_file(status)) {
        return unexpected("Capture path must be a regular file, not a pipe or device.");
    }

    input.open(path, std::ios::binary);

    if (!input) {
        return unexpected("Cannot read capture file. Check its permissions and try again.");
    }

    std::map<string, size_t> sessions;
    read_stats = scan_capture(
        input,
        [&](const CaptureRecord& record, const CaptureRecordLocation& location) {
            if (records.size() >= maximum_records) {
                limit_reached = true;
                return;
            }

            auto session = sessions.lower_bound(record.session);

            if (session == sessions.end() || session->first != record.session) {
                if (sessions.size() >= MAXIMUM_CAPTURE_SESSIONS) {
                    limit_reached = true;
                    return;
                }

                session = sessions.emplace_hint(session, record.session, session_ids.size());
                session_ids.push_back(record.session);
            }

            records.push_back(make_index_entry(record, location, session->second));
        },
        [this](uint64_t line, string_view problem) {
            if (diagnostics.size() < MAXIMUM_CAPTURE_DIAGNOSTICS) {
                diagnostics.push_back("Line " + to_string(line) + ": " + string(problem));
            }
        },
        cancellation
    );

    if (read_stats.cancelled) {
        return unexpected("Capture indexing cancelled.");
    }

    if (read_stats.io_error) {
        diagnostics.push_back("Read failed; the index is incomplete.");
    }

    if (limit_reached) {
        diagnostics.push_back("Index limit reached (" + to_string(maximum_records) + " records / " + to_string(MAXIMUM_CAPTURE_SESSIONS) +
            " sessions); only indexed records are browsable. CLI inspection can scan all records.");
    }

    return {};
}

expected<CaptureRecord, string> CaptureIndex::load(size_t index) {
    if (index >= records.size()) {
        return unexpected("No record selected");
    }

    return load_indexed_record(input, records[index]);
}

expected<CaptureIndexReader, string> CaptureIndex::reader() const {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) {
        return unexpected("Capture source is no longer a readable regular file. Reload the capture.");
    }

    CaptureIndexReader result(path);

    if (!result.input) {
        return unexpected("Capture source could not be opened for reconstruction. Reload the capture.");
    }

    return result;
}

string_view CaptureIndex::event_name(unsigned int event) {
    if (event < event_names.size()) {
        return event_names[event];
    }

    return "unknown";
}

CaptureIndexReader::CaptureIndexReader(const std::filesystem::path& path) : input(path, std::ios::binary) {
}

expected<CaptureRecord, string> CaptureIndexReader::load(const CaptureIndexEntry& entry) {
    return load_indexed_record(input, entry);
}

}
