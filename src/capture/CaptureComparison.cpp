#include "capture/CaptureComparison.hpp"
#include "control/PacketInspection.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::map;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr string_view HELP = "Usage: m1tmc compare-packets <left-capture> <left-line> <right-capture> <right-line> [--left-payload <original|result|replacement>] [--right-payload <original|result|replacement>]\n"
    "Lines are positive physical JSONL line numbers shown by inspect-capture and L in the TUI.\n"
    "Default variant: original. Only the two selected records are validated. Files are read-only.\n"
    "Byte comparison needs full payloads. Named-field comparison also needs identical context/ID and complete decodes.\n"
    "Exit 0 means the comparison ran (differences or missing bytes are not errors); exit 1 means a selection/read error.\n";

string display(string_view value) {
    string bounded(value.substr(0, 256));
    if (value.size() > 256) bounded += "...";
    return json(bounded).dump(-1, ' ', true, json::error_handler_t::replace);
}

const char* decode_status(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete: return "complete";
        case StructuredDecodeStatus::Partial: return "partial";
        case StructuredDecodeStatus::Malformed: return "malformed";
        default: return "unknown";
    }
}

void identify(ostringstream& output, string_view label, const CapturedPacketSnapshot& snapshot) {
    output << label << ": " << display(snapshot.source) << " line=" << snapshot.line << " session=" << display(snapshot.session) << " sequence=" << snapshot.sequence << " variant=" << capture_payload_name(snapshot.variant) << '\n';
    output << "  protocol=" << snapshot.context.protocol_version << ' ' << (snapshot.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " id=0x" << std::hex << snapshot.packet.identifier << std::dec << " name=" << packet_name({snapshot.packet.identifier, {}}, snapshot.context) << " payload_bytes=" << snapshot.packet.payload_size << (snapshot.packet.payload ? " full" : " metadata-only") << " timestamp_unix_us=" << snapshot.timestamp << '\n';
}

bool flatten(const vector<PacketField>& fields, const string& prefix, map<string, const PacketField*>& leaves) {
    for (const auto& field : fields) {
        const auto path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        const bool data = field.type == "pstring" || field.type.ends_with(" / pstring") || field.type == "buffer" || field.type.ends_with(" / buffer") || (field.encoding && field.encoding->kind == "string");
        if (field.children.empty() || data) { if (!leaves.emplace(path, &field).second) return false; }
        if (!flatten(field.children, path, leaves)) return false;
    }
    return true;
}

bool same_encoding(const PacketField& left, const PacketField& right, span<const std::byte> a, span<const std::byte> b) {
    if (left.encoding && right.encoding && (left.encoding->bits || right.encoding->bits)) return true;
    if (left.length != right.length || left.offset > a.size() || left.length > a.size() - left.offset || right.offset > b.size() || right.length > b.size() - right.offset) return false;
    return std::equal(a.begin() + left.offset, a.begin() + left.offset + left.length, b.begin() + right.offset);
}

void compare_fields(ostringstream& output, const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    if (left.context.protocol_version != right.context.protocol_version || left.context.state != right.context.state || left.context.direction != right.context.direction || left.packet.identifier != right.packet.identifier) {
        output << "Named-field comparison skipped: packet context or ID differs. Byte offsets alone do not identify equivalent fields.\n";
        return;
    }
    const auto a = decode_packet_structure({left.packet.identifier, *left.packet.payload}, left.context);
    const auto b = decode_packet_structure({right.packet.identifier, *right.packet.payload}, right.context);
    if (a.status != StructuredDecodeStatus::Complete || b.status != StructuredDecodeStatus::Complete) {
        output << "Named-field comparison unavailable: left=" << decode_status(a.status) << ", right=" << decode_status(b.status) << ".\n";
        if (!a.message.empty()) output << "Left decode: " << display(a.message) << '\n';
        if (!b.message.empty()) output << "Right decode: " << display(b.message) << '\n';
        return;
    }
    map<string, const PacketField*> a_fields, b_fields;
    if (!flatten(a.fields, "", a_fields) || !flatten(b.fields, "", b_fields)) { output << "Named-field comparison unavailable: ambiguous field paths.\n"; return; }
    std::set<string> paths;
    for (const auto& [path, field] : a_fields) { static_cast<void>(field); paths.insert(path); }
    for (const auto& [path, field] : b_fields) { static_cast<void>(field); paths.insert(path); }
    size_t changes = 0;
    output << "Named fields (left -> right; at most 32 changes shown):\n";
    for (const auto& path : paths) {
        const auto a_field = a_fields.find(path);
        const auto b_field = b_fields.find(path);
        const auto* before = a_field == a_fields.end() ? nullptr : a_field->second;
        const auto* after = b_field == b_fields.end() ? nullptr : b_field->second;
        const bool same_value = before && after && before->type == after->type && before->value == after->value;
        if (same_value && same_encoding(*before, *after, *left.packet.payload, *right.packet.payload)) continue;
        if (changes++ >= 32) continue;
        output << display(path) << ": ";
        if (before) output << display(before->value) << " [" << display(before->type) << ", @" << before->offset << '+' << before->length << ']'; else output << "<absent>";
        output << " -> ";
        if (after) output << display(after->value) << " [" << display(after->type) << ", @" << after->offset << '+' << after->length << ']'; else output << "<absent>";
        if (same_value) output << " (encoding changed; displayed values are equal)";
        output << '\n';
    }
    output << changes << " changed fields. Packed fields may overlap.\n";
}

expected<uint64_t, string> line_number(string_view text) {
    uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !value) return unexpected("Line numbers must be positive decimal integers");
    return value;
}

expected<CapturePayloadSelection, string> selection(string_view text) {
    if (text == "original") return CapturePayloadSelection::Original;
    if (text == "result") return CapturePayloadSelection::Result;
    if (text == "replacement") return CapturePayloadSelection::Replacement;
    return unexpected("Comparison payload must be original, result or replacement");
}

expected<CapturedPacketSnapshot, string> load_snapshot(string_view path, uint64_t line, CapturePayloadSelection variant) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::path(path), error)) return unexpected("Capture path must be a readable regular file");
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) return unexpected("Cannot open capture file");
    auto record = read_capture_line(input, line);
    if (!record) return unexpected(record.error());
    return snapshot_capture_packet(*record, variant, string(path), line);
}

}

expected<CapturedPacketSnapshot, string> snapshot_capture_packet(const CaptureRecord& record, CapturePayloadSelection variant, string source, uint64_t line) {
    if (variant == CapturePayloadSelection::Any) return unexpected("Select one payload variant for comparison");
    const auto& packet = variant == CapturePayloadSelection::Original ? record.original : variant == CapturePayloadSelection::Replacement ? record.replacement : record.result_is_original ? record.original : record.result;
    if (!packet) return unexpected("Selected " + string(capture_payload_name(variant)) + " packet variant is absent from this record");
    return CapturedPacketSnapshot{move(source), line, record.session, record.sequence, record.fields["timestamp_unix_us"].get<uint64_t>(), record.context, variant, *packet};
}

string compare_captured_packets(const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    ostringstream output;
    output << "CAPTURED PACKET COMPARISON | read-only snapshots\n";
    identify(output, "Left / baseline", left);
    identify(output, "Right / selected", right);
    if (!left.packet.payload || !right.packet.payload) {
        output << "Byte and named-field comparison unavailable: " << (!left.packet.payload && !right.packet.payload ? "both payloads" : !left.packet.payload ? "left payload" : "right payload") << " were not recorded.\n";
        output << (left.packet.payload_size == right.packet.payload_size ? "Equal recorded lengths do not establish byte equality.\n" : "Recorded payload lengths differ.\n");
        return output.str();
    }
    output << "Byte differences (left -> right, payload-relative; positional comparison, not insertion alignment):\n";
    output << compare_packet_payloads(*left.packet.payload, *right.packet.payload, "left", "right") << '\n';
    compare_fields(output, left, right);
    return output.str();
}

int run_capture_comparison(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") { output << HELP; return 0; }
    if (arguments.size() < 4) { errors << HELP; return 1; }
    const auto left_line = line_number(arguments[1]);
    const auto right_line = line_number(arguments[3]);
    if (!left_line || !right_line) { errors << "Line numbers must be positive decimal integers.\n"; return 1; }
    auto left_variant = CapturePayloadSelection::Original;
    auto right_variant = CapturePayloadSelection::Original;
    for (size_t index = 4; index < arguments.size(); index += 2) {
        if (index + 1 == arguments.size()) { errors << "Missing payload variant.\n"; return 1; }
        const auto value = selection(arguments[index + 1]);
        if (!value) { errors << value.error() << '\n'; return 1; }
        if (arguments[index] == "--left-payload") left_variant = *value;
        else if (arguments[index] == "--right-payload") right_variant = *value;
        else { errors << "Unknown comparison option.\n"; return 1; }
    }
    const auto left = load_snapshot(arguments[0], *left_line, left_variant);
    if (!left) { errors << "Left line " << *left_line << ": " << display(left.error()) << '\n'; return 1; }
    const auto right = load_snapshot(arguments[2], *right_line, right_variant);
    if (!right) { errors << "Right line " << *right_line << ": " << display(right.error()) << '\n'; return 1; }
    output << compare_captured_packets(*left, *right);
    return 0;
}

}
