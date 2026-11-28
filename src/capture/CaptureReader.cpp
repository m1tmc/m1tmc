// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureReader.hpp"

#include <limits>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr uint64_t fingerprint_start = 14695981039346656037ULL;
constexpr uint64_t fingerprint_multiplier = 1099511628211ULL;

}

CaptureReadStats scan_capture(std::istream& input, const std::function<void(const CaptureRecord&, const CaptureRecordLocation&)>& on_record, const std::function<void(uint64_t, string_view)>& on_problem, std::stop_token cancellation) {
    CaptureReadStats stats;

    if (cancellation.stop_requested()) {
        stats.cancelled = true;
        return stats;
    }

    if (!input.good()) {
        stats.io_error = true;
        return stats;
    }

    CaptureRecordLocation location;
    location.fingerprint = fingerprint_start;
    string line;

    const auto consume_line = [&](bool newline) {
        location.line = ++stats.lines;

        if (location.length - newline > CAPTURE_LINE_LIMIT) {
            ++stats.invalid;
            on_problem(location.line, "Record exceeds the 16 MiB line limit");
        } else {
            const auto parsed = parse_capture_record(line);

            if (parsed) {
                ++stats.records;
                on_record(*parsed, location);
            } else {
                ++stats.invalid;
                on_problem(location.line, parsed.error());
            }
        }

        location.offset += location.length;
        location.length = 0;
        location.fingerprint = fingerprint_start;
        line.clear();
    };

    try {
        auto* buffer = input.rdbuf();

        for (auto value = buffer->sbumpc(); value != std::char_traits<char>::eof(); value = buffer->sbumpc()) {
            if ((location.length % 4096 == 0) && cancellation.stop_requested()) {
                stats.cancelled = true;
                return stats;
            }

            ++location.length;
            location.fingerprint = (location.fingerprint ^ static_cast<unsigned char>(value)) * fingerprint_multiplier;

            if (value == '\n') {
                consume_line(true);
            } else if (line.size() < CAPTURE_LINE_LIMIT) {
                line.push_back(static_cast<char>(value));
            }
        }

        if (location.length) {
            consume_line(false);
        }

        stats.io_error = input.bad();
    } catch (const std::ios_base::failure&) {
        stats.io_error = true;
    }

    return stats;
}

expected<CaptureRecord, string> read_capture_line(std::istream& input, uint64_t requested) {
    if (!requested || !input.good()) {
        return unexpected("Invalid line number or unreadable capture");
    }

    string text;

    try {
        for (uint64_t line = 1; line < requested && input; ++line) {
            input.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
        }

        if (input.bad()) {
            return unexpected("Capture read failed");
        }

        if (!input) {
            return unexpected("Requested line does not exist in the capture");
        }

        auto* buffer = input.rdbuf();

        for (auto value = buffer->sbumpc(); value != std::char_traits<char>::eof(); value = buffer->sbumpc()) {
            if (value == '\n') {
                return parse_capture_record(text);
            }

            if (text.size() == CAPTURE_LINE_LIMIT) {
                return unexpected("Selected record exceeds the 16 MiB line limit");
            }

            text.push_back(static_cast<char>(value));
        }

        if (input.bad()) {
            return unexpected("Capture read failed");
        }

        if (!text.empty()) {
            return parse_capture_record(text);
        }

        return unexpected("Requested line does not exist in the capture");
    } catch (const std::ios_base::failure&) {
        return unexpected("Capture read failed");
    }
}

uint64_t capture_fingerprint(string_view bytes) {
    uint64_t fingerprint = fingerprint_start;

    for (unsigned char value : bytes) {
        fingerprint = (fingerprint ^ value) * fingerprint_multiplier;
    }

    return fingerprint;
}

CaptureReadStats read_capture(std::istream& input, const std::function<void(const CaptureRecord&, uint64_t)>& on_record, const std::function<void(uint64_t, string_view)>& on_problem) {
    const auto record = [&on_record](const CaptureRecord& value, const CaptureRecordLocation& location) {
        on_record(value, location.line);
    };

    return scan_capture(input, record, on_problem);
}

}
