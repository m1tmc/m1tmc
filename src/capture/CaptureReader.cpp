// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureReader.hpp"

#include "codec/Hex.hpp"

#include <limits>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::int32_t;
using std::optional;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr int MAXIMUM_CAPTURE_JSON_DEPTH = 64;
constexpr size_t MAXIMUM_CAPTURE_JSON_TOKENS = 100000;

constexpr uint64_t fingerprint_start = 14695981039346656037ULL;
constexpr uint64_t fingerprint_multiplier = 1099511628211ULL;

uint64_t read_number(const json& object, string_view key, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    const auto& value = object.at(string(key));
    if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) {
        throw runtime_error(string(key) + " must be a nonnegative integer");
    }
    const uint64_t result = value.get<uint64_t>();
    if (result > maximum) {
        throw runtime_error(string(key) + " exceeds its range");
    }
    return result;
}

const string& read_text(const json& object, string_view key, size_t limit = 1024) {
    const auto& value = object.at(string(key));
    if (!value.is_string() || value.get_ref<const string&>().size() > limit) {
        throw runtime_error(string(key) + " must be a bounded string");
    }
    return value.get_ref<const string&>();
}

std::vector<byte> read_payload_hex(const json& packet, uint64_t payload_size) {
    const auto& hex = read_text(packet, "payload_hex", CAPTURE_LINE_LIMIT);
    if (hex.size() % 2 || hex.size() / 2 != payload_size) {
        throw runtime_error("payload_hex length does not match payload_size");
    }
    std::vector<byte> payload;
    payload.reserve(hex.size() / 2);
    for (size_t index = 0; index < hex.size(); index += 2) {
        const int high = hexadecimal_digit(hex[index]);
        const int low = hexadecimal_digit(hex[index + 1]);
        if (high < 0 || low < 0) {
            throw runtime_error("payload_hex contains a non-hexadecimal character");
        }
        payload.push_back(static_cast<byte>((high << 4) | low));
    }
    return payload;
}

CapturedPacket read_packet(const json& value, bool full, const optional<CapturedPacket>& original = {}) {
    CapturedPacket result;
    result.identifier = static_cast<int32_t>(read_number(value, "id", std::numeric_limits<int32_t>::max()));
    result.payload_size = read_number(value, "payload_size", std::numeric_limits<int32_t>::max());
    if (value.contains("payload_hex") && value.contains("payload_ref")) {
        throw runtime_error("Packet has both payload bytes and a reference");
    }
    if (value.contains("payload_hex")) {
        if (!full) {
            throw runtime_error("Metadata record unexpectedly contains payload bytes");
        }
        result.payload = read_payload_hex(value, result.payload_size);
    } else if (value.contains("payload_ref")) {
        if (!full || read_text(value, "payload_ref") != "original.payload_hex" || !original || !original->payload ||
            original->payload_size != result.payload_size) {
            throw runtime_error("Unresolved payload_ref");
        }
        result.payload = original->payload;
    } else if (full) {
        throw runtime_error("Full packet record is missing payload bytes");
    }
    return result;
}

bool read_header(CaptureRecord& record) {
    const auto& fields = record.fields;
    if (!fields.is_object()) {
        throw runtime_error("Record must be a JSON object");
    }
    if (read_number(fields, "schema_version") != 3) {
        throw runtime_error("Unsupported schema_version; this reader supports version 3");
    }
    const auto& mode = read_text(fields, "payload_mode");
    if (mode != "full" && mode != "metadata") {
        throw runtime_error("Invalid payload_mode");
    }
    record.session = read_text(fields, "session_id");
    record.sequence = read_number(fields, "sequence");
    if (record.session.empty() || !record.sequence) {
        throw runtime_error("Session and positive sequence are required");
    }
    record.context.protocol_version = static_cast<int32_t>(read_number(fields, "protocol", std::numeric_limits<int32_t>::max()));
    const auto& state = read_text(fields, "state");
    if (state == "handshake") {
        record.context.state = ProtocolState::Handshake;
    } else if (state == "status") {
        record.context.state = ProtocolState::Status;
    } else if (state == "login") {
        record.context.state = ProtocolState::Login;
    } else if (state == "configuration") {
        record.context.state = ProtocolState::Configuration;
    } else if (state == "play") {
        record.context.state = ProtocolState::Play;
    } else {
        throw runtime_error("Invalid protocol state");
    }
    const auto& direction = read_text(fields, "direction");
    if (direction == "client_to_server") {
        record.context.direction = PacketDirection::ClientToServer;
    } else if (direction == "server_to_client") {
        record.context.direction = PacketDirection::ServerToClient;
    } else {
        throw runtime_error("Invalid packet direction");
    }
    read_number(fields, "timestamp_unix_us");
    read_number(fields, "elapsed_us");
    read_number(fields, "dropped_events_before");
    record.event = read_text(fields, "event");
    return mode == "full";
}

void read_processed_record(CaptureRecord& record, bool full) {
    const auto& fields = record.fields;
    record.original = read_packet(fields.at("original"), full);
    const auto& result = fields.at("result");
    if (!result.is_null()) {
        if (result.contains("ref")) {
            if (result.size() != 1 || read_text(result, "ref") != "original") {
                throw runtime_error("Unresolved result reference");
            }
            record.result_is_original = true;
        } else {
            record.result = read_packet(result, full, record.original);
        }
    }
    read_text(fields, "processing_status");
    const auto& transform = fields.at("transform");
    if (!transform.is_null()) {
        const auto& action = read_text(transform, "action");
        if (action != "pass" && action != "modify" && action != "drop") {
            throw runtime_error("Invalid transform action");
        }
        if (action == "drop" && !result.is_null()) {
            throw runtime_error("Dropped packet unexpectedly has a result");
        }
    }
    if (record.event == "play_packet_injected") {
        if (read_number(fields, "send_sequence") != record.sequence || read_text(fields, "delivery_status") != "queued") {
            throw runtime_error("Invalid injection identity or status");
        }
    }
}

void read_interception_record(CaptureRecord& record, bool full) {
    const auto& fields = record.fields;
    read_number(fields, "packet_id", std::numeric_limits<int32_t>::max());
    if (!read_number(fields, "held_sequence")) {
        throw runtime_error("Invalid held sequence");
    }
    read_text(fields, "action");
    read_number(fields, "buffered_frames");
    read_number(fields, "buffered_bytes");
    if (fields.contains("replacement")) {
        record.replacement = read_packet(fields.at("replacement"), full);
    }
}

void read_delivery_record(const CaptureRecord& record) {
    const auto& fields = record.fields;
    read_number(fields, "packet_id", std::numeric_limits<int32_t>::max());
    if (record.event == "play_packet_interception_delivery") {
        if (!read_number(fields, "release_sequence") || !read_number(fields, "held_sequence")) {
            throw runtime_error("Invalid release identity");
        }
    } else if (!read_number(fields, "send_sequence")) {
        throw runtime_error("Invalid send identity");
    }
    const auto& status = read_text(fields, "delivery_status");
    if (status != "written" && status != "failed") {
        throw runtime_error("Invalid delivery status");
    }
    if (status == "failed") {
        read_text(fields, "error", CAPTURE_LINE_LIMIT);
    }
}

void read_event(CaptureRecord& record, bool full) {
    if (record.event == "play_packet_processed" || record.event == "play_packet_injected") {
        read_processed_record(record, full);
    } else if (record.event == "play_packet_interception") {
        read_interception_record(record, full);
    } else if (record.event == "play_packet_delivery" || record.event == "play_packet_interception_delivery") {
        read_delivery_record(record);
    } else {
        throw runtime_error("Unsupported event type");
    }
}

}

expected<CaptureRecord, string> parse_capture_record(string_view line) {
    if (line.size() > CAPTURE_LINE_LIMIT) {
        return unexpected("Record exceeds the 16 MiB line limit");
    }
    if (line.find('\0') != string_view::npos) {
        return unexpected("Record contains a null byte");
    }
    try {
        CaptureRecord record;
        size_t tokens = 0;
        record.fields = json::parse(line, [&tokens](int depth, json::parse_event_t, json&) {
            if (++tokens > MAXIMUM_CAPTURE_JSON_TOKENS) {
                throw runtime_error("JSON record exceeds its structural limit");
            }
            if (depth > MAXIMUM_CAPTURE_JSON_DEPTH) {
                throw runtime_error("JSON nesting exceeds 64 levels");
            }
            return true;
        });
        const bool full = read_header(record);
        read_event(record, full);
        return record;
    } catch (const json::exception&) {
        return unexpected("Malformed JSON or missing/invalid record fields");
    } catch (const runtime_error& error) {
        return unexpected(error.what());
    }
}

CaptureReadStats scan_capture(std::istream& input, const std::function<void(const CaptureRecord&, const CaptureRecordLocation&)>& on_record,
    const std::function<void(uint64_t, string_view)>& on_problem, std::stop_token cancellation) {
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

CaptureReadStats read_capture(
    std::istream& input, const std::function<void(const CaptureRecord&, uint64_t)>& on_record, const std::function<void(uint64_t, string_view)>& on_problem) {
    return scan_capture(
        input, [&on_record](const CaptureRecord& value, const CaptureRecordLocation& location) { on_record(value, location.line); }, on_problem);
}

}
