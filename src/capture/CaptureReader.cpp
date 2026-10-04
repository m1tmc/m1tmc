#include "capture/CaptureReader.hpp"

#include <limits>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::int32_t;
using std::move;
using std::optional;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

uint64_t number(const json& object, string_view key, uint64_t maximum = std::numeric_limits<uint64_t>::max()) {
    const auto& value = object.at(string(key));
    if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) throw runtime_error(string(key) + " must be a nonnegative integer");
    const auto result = value.get<uint64_t>();
    if (result > maximum) throw runtime_error(string(key) + " exceeds its range");
    return result;
}

string text(const json& object, string_view key, size_t limit = 1024) {
    const auto& value = object.at(string(key));
    if (!value.is_string() || value.get_ref<const string&>().size() > limit) throw runtime_error(string(key) + " must be a bounded string");
    return value.get<string>();
}

int hex_digit(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

CapturedPacket packet(const json& value, bool full, const optional<CapturedPacket>& original = {}) {
    CapturedPacket result;
    result.identifier = static_cast<int32_t>(number(value, "id", std::numeric_limits<int32_t>::max()));
    result.payload_size = number(value, "payload_size", std::numeric_limits<int32_t>::max());
    if (value.contains("payload_hex") && value.contains("payload_ref")) throw runtime_error("Packet has both payload bytes and a reference");
    if (value.contains("payload_hex")) {
        if (!full) throw runtime_error("Metadata record unexpectedly contains payload bytes");
        const auto hex = text(value, "payload_hex", CAPTURE_LINE_LIMIT);
        if (hex.size() % 2 || hex.size() / 2 != result.payload_size) throw runtime_error("payload_hex length does not match payload_size");
        result.payload.emplace();
        result.payload->reserve(hex.size() / 2);
        for (size_t index = 0; index < hex.size(); index += 2) {
            const int high = hex_digit(hex[index]);
            const int low = hex_digit(hex[index + 1]);
            if (high < 0 || low < 0) throw runtime_error("payload_hex contains a non-hexadecimal character");
            result.payload->push_back(static_cast<byte>((high << 4) | low));
        }
    } else if (value.contains("payload_ref")) {
        if (!full || text(value, "payload_ref") != "original.payload_hex" || !original || !original->payload || original->payload_size != result.payload_size) throw runtime_error("Unresolved payload_ref");
        result.payload = original->payload;
    } else if (full) throw runtime_error("Full packet record is missing payload bytes");
    return result;
}

}

expected<CaptureRecord, string> parse_capture_record(string_view line) {
    if (line.size() > CAPTURE_LINE_LIMIT) return unexpected("Record exceeds the 16 MiB line limit");
    try {
        CaptureRecord record;
        size_t tokens = 0;
        record.fields = json::parse(line, [&](int depth, json::parse_event_t, json&) {
            if (++tokens > 100000) throw runtime_error("JSON record exceeds its structural limit");
            if (depth > 64) throw runtime_error("JSON nesting exceeds 64 levels");
            return true;
        });
        const auto& fields = record.fields;
        if (!fields.is_object()) return unexpected("Record must be a JSON object");
        if (number(fields, "schema_version") != 3) return unexpected("Unsupported schema_version; this reader supports version 3");
        const auto mode = text(fields, "payload_mode");
        if (mode != "full" && mode != "metadata") return unexpected("Invalid payload_mode");
        const bool full = mode == "full";
        record.session = text(fields, "session_id");
        record.sequence = number(fields, "sequence");
        if (record.session.empty() || !record.sequence) return unexpected("Session and positive sequence are required");
        record.context.protocol_version = static_cast<int32_t>(number(fields, "protocol", std::numeric_limits<int32_t>::max()));
        if (text(fields, "state") != "play") return unexpected("Only Play capture records are supported");
        record.context.state = ProtocolState::Play;
        const auto direction = text(fields, "direction");
        if (direction != "client_to_server" && direction != "server_to_client") return unexpected("Invalid packet direction");
        record.context.direction = direction == "client_to_server" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
        number(fields, "timestamp_unix_us");
        number(fields, "elapsed_us");
        number(fields, "dropped_events_before");
        record.event = text(fields, "event");
        if (record.event == "play_packet_processed" || record.event == "play_packet_injected") {
            record.original = packet(fields.at("original"), full);
            const auto& result = fields.at("result");
            if (!result.is_null()) {
                if (result.contains("ref")) {
                    if (result.size() != 1 || text(result, "ref") != "original") return unexpected("Unresolved result reference");
                    record.result_is_original = true;
                } else record.result = packet(result, full, record.original);
            }
            text(fields, "processing_status");
            const auto& transform = fields.at("transform");
            if (!transform.is_null()) {
                const auto action = text(transform, "action");
                if (action != "pass" && action != "modify" && action != "drop") return unexpected("Invalid transform action");
                if (action == "drop" && !result.is_null()) return unexpected("Dropped packet unexpectedly has a result");
            }
            if (record.event == "play_packet_injected") {
                if (number(fields, "send_sequence") != record.sequence || text(fields, "delivery_status") != "queued") return unexpected("Invalid injection identity or status");
            }
        } else if (record.event == "play_packet_interception") {
            number(fields, "packet_id", std::numeric_limits<int32_t>::max());
            if (!number(fields, "held_sequence")) return unexpected("Invalid held sequence");
            text(fields, "action");
            number(fields, "buffered_frames");
            number(fields, "buffered_bytes");
            if (fields.contains("replacement")) record.replacement = packet(fields.at("replacement"), full);
        } else if (record.event == "play_packet_delivery" || record.event == "play_packet_interception_delivery") {
            number(fields, "packet_id", std::numeric_limits<int32_t>::max());
            if (record.event == "play_packet_interception_delivery") {
                if (!number(fields, "release_sequence") || !number(fields, "held_sequence")) return unexpected("Invalid release identity");
            } else if (!number(fields, "send_sequence")) return unexpected("Invalid send identity");
            const auto status = text(fields, "delivery_status");
            if (status != "written" && status != "failed") return unexpected("Invalid delivery status");
            if (status == "failed") text(fields, "error", CAPTURE_LINE_LIMIT);
        } else return unexpected("Unsupported event type");
        return record;
    } catch (const json::exception&) {
        return unexpected("Malformed JSON or missing/invalid record fields");
    } catch (const runtime_error& error) {
        return unexpected(error.what());
    }
}

CaptureReadStats scan_capture(std::istream& input, const std::function<void(const CaptureRecord&, const CaptureRecordLocation&)>& record, const std::function<void(uint64_t, string_view)>& problem) {
    CaptureReadStats stats;
    if (!input.good()) { stats.io_error = true; return stats; }
    CaptureRecordLocation location;
    location.fingerprint = 14695981039346656037ULL;
    string line;
    bool oversized = false;
    const auto consume = [&] {
        location.line = ++stats.lines;
        if (oversized) {
            ++stats.invalid;
            problem(stats.lines, "Record exceeds the 16 MiB line limit");
        } else {
            const auto parsed = parse_capture_record(line);
            if (parsed) { ++stats.records; record(*parsed, location); }
            else { ++stats.invalid; problem(stats.lines, parsed.error()); }
        }
        location.offset += location.length;
        location.length = 0;
        location.fingerprint = 14695981039346656037ULL;
        line.clear();
        oversized = false;
    };
    try {
        auto* buffer = input.rdbuf();
        for (auto value = buffer->sbumpc(); value != std::char_traits<char>::eof(); value = buffer->sbumpc()) {
            ++location.length;
            location.fingerprint = (location.fingerprint ^ static_cast<unsigned char>(value)) * 1099511628211ULL;
            if (value == '\n') consume();
            else if (line.size() < CAPTURE_LINE_LIMIT) line.push_back(static_cast<char>(value));
            else oversized = true;
        }
        if (!line.empty() || oversized) consume();
        stats.io_error = input.bad();
    } catch (const std::ios_base::failure&) { stats.io_error = true; }
    return stats;
}

expected<CaptureRecord, string> read_capture_line(std::istream& input, uint64_t requested) {
    if (!requested || !input.good()) return unexpected("Invalid line number or unreadable capture");
    uint64_t line = 1;
    string text;
    try {
        auto* buffer = input.rdbuf();
        for (auto value = buffer->sbumpc(); value != std::char_traits<char>::eof(); value = buffer->sbumpc()) {
            if (value == '\n') {
                if (line == requested) return parse_capture_record(text);
                ++line;
            } else if (line == requested) {
                if (text.size() == CAPTURE_LINE_LIMIT) return unexpected("Selected record exceeds the 16 MiB line limit");
                text.push_back(static_cast<char>(value));
            }
        }
        if (input.bad()) return unexpected("Capture read failed");
        if (line == requested && !text.empty()) return parse_capture_record(text);
        return unexpected("Requested line does not exist in the capture");
    } catch (const std::ios_base::failure&) { return unexpected("Capture read failed"); }
}

uint64_t capture_fingerprint(string_view bytes) {
    uint64_t fingerprint = 14695981039346656037ULL;
    for (unsigned char value : bytes) fingerprint = (fingerprint ^ value) * 1099511628211ULL;
    return fingerprint;
}

CaptureReadStats read_capture(std::istream& input, const std::function<void(const CaptureRecord&, uint64_t)>& record, const std::function<void(uint64_t, string_view)>& problem) {
    return scan_capture(input, [&](const CaptureRecord& value, const CaptureRecordLocation& location) { record(value, location.line); }, problem);
}

}
