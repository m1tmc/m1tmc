// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureAnalysis.hpp"
#include "capture/CaptureReader.hpp"
#include "capture/CaptureInput.hpp"

#include <filesystem>
#include <fstream>

namespace m1tmc {

struct CaptureIndexEntry {
    CaptureRecordLocation location;
    PacketContext context;
    std::uint64_t sequence = 0;
    std::uint64_t timestamp_unix_us = 0;
    std::string name;
    std::uint64_t payload_size = 0;
    std::size_t session = 0;
    std::int32_t identifier = 0;
    std::optional<std::int32_t> result_identifier;
    std::optional<std::int32_t> replacement_identifier;
    unsigned int event = 0;
    bool has_payload = false;
    CaptureOutcome outcome = CaptureOutcome::None;
    bool written = false;
    CaptureObservation observation() const { return {context, identifier, payload_size, event, has_payload, outcome, written}; }
};

class CaptureIndexReader {
public:
    std::expected<CaptureRecord, std::string> load(const CaptureIndexEntry& entry);

private:
    friend class CaptureIndex;
    explicit CaptureIndexReader(const std::filesystem::path& path);
    CaptureInput input;
};

class CaptureIndex {
public:
    explicit CaptureIndex(std::filesystem::path path, std::size_t maximum_records = 250000);
    std::expected<void, std::string> open(std::stop_token cancellation = {});
    std::expected<CaptureRecord, std::string> load(std::size_t index);
    std::expected<CaptureIndexReader, std::string> reader() const;
    const std::vector<CaptureIndexEntry>& entries() const { return records; }
    const std::vector<std::string>& sessions() const { return session_ids; }
    const CaptureReadStats& stats() const { return read_stats; }
    const std::vector<std::string>& problems() const { return diagnostics; }
    bool limited() const { return limit_reached; }
    const std::filesystem::path& file_path() const { return path; }
    std::string name() const { return path.filename().string(); }
    static std::string_view event_name(unsigned int event);

private:
    std::filesystem::path path;
    CaptureInput input;
    std::vector<CaptureIndexEntry> records;
    std::vector<std::string> session_ids;
    std::vector<std::string> diagnostics;
    CaptureReadStats read_stats;
    std::size_t maximum_records;
    bool limit_reached = false;
};

}
