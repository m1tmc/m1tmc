// SPDX-License-Identifier: MPL-2.0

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

constexpr size_t MAXIMUM_FIELD_DISPLAY_CHARACTERS = 256;
constexpr size_t MAXIMUM_DISPLAYED_FIELD_CHANGES = 32;

constexpr string_view HELP = "Usage: m1tmc compare-packets <left-capture> <left-line> <right-capture> <right-line> "
                             "[--left-payload <original|result|replacement>] [--right-payload <original|result|replacement>]\n"
                             "Lines are positive physical JSONL line numbers shown by inspect-capture and L in the TUI.\n"
                             "Default variant: original. Only the two selected records are validated. Files are read-only.\n"
                             "Byte comparison needs full payloads. Named-field comparison also needs identical context/ID and complete decodes.\n"
                             "Exit 0 means the comparison ran (differences or missing bytes are not errors); exit 1 means a selection/read error.\n";

string display(string_view value) {
    string bounded(value.substr(0, MAXIMUM_FIELD_DISPLAY_CHARACTERS));
    if (value.size() > MAXIMUM_FIELD_DISPLAY_CHARACTERS) {
        bounded += "...";
    }
    return json(bounded).dump(-1, ' ', true, json::error_handler_t::replace);
}

const char* decode_status(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete:
            return "complete";
        case StructuredDecodeStatus::Partial:
            return "partial";
        case StructuredDecodeStatus::Malformed:
            return "malformed";
        default:
            return "unknown";
    }
}

void identify(ostringstream& output, string_view label, const CapturedPacketSnapshot& snapshot) {
    output << label << ": " << display(snapshot.source) << " line=" << snapshot.line << " session=" << display(snapshot.session)
           << " sequence=" << snapshot.sequence << " variant=" << capture_payload_name(snapshot.variant) << '\n';
    output << "  protocol=" << snapshot.context.protocol_version << ' ' << (snapshot.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c")
           << " id=0x" << std::hex << snapshot.packet.identifier << std::dec << " name=" << packet_name({snapshot.packet.identifier, {}}, snapshot.context)
           << " payload_bytes=" << snapshot.packet.payload_size << (snapshot.packet.payload ? " full" : " metadata-only")
           << " timestamp_unix_us=" << snapshot.timestamp << '\n';
}

bool collect_leaf_fields(const vector<PacketField>& fields, const string& prefix, map<string, const PacketField*>& leaves) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        const bool data = field.type == "pstring" || field.type.ends_with(" / pstring") || field.type == "buffer" || field.type.ends_with(" / buffer") ||
            (field.encoding && field.encoding->kind == "string");
        if (field.children.empty() || data) {
            if (!leaves.emplace(path, &field).second) {
                return false;
            }
        }
        if (!collect_leaf_fields(field.children, path, leaves)) {
            return false;
        }
    }
    return true;
}

const PacketField* find_field(const map<string, const PacketField*>& fields, const string& path) {
    const auto found = fields.find(path);
    if (found == fields.end()) {
        return nullptr;
    }
    return found->second;
}

bool same_encoding(const PacketField& left, const PacketField& right, span<const std::byte> left_bytes, span<const std::byte> right_bytes) {
    if (left.encoding && right.encoding && (left.encoding->bits || right.encoding->bits)) {
        return true;
    }
    if (left.length != right.length || left.offset > left_bytes.size() || left.length > left_bytes.size() - left.offset || right.offset > right_bytes.size() ||
        right.length > right_bytes.size() - right.offset) {
        return false;
    }
    return std::equal(left_bytes.begin() + left.offset, left_bytes.begin() + left.offset + left.length, right_bytes.begin() + right.offset);
}

void print_field(ostringstream& output, const PacketField* field) {
    if (!field) {
        output << "<absent>";
        return;
    }
    output << display(field->value) << " [" << display(field->type) << ", @" << field->offset << '+' << field->length << ']';
}

void compare_fields(ostringstream& output, const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    if (left.context.protocol_version != right.context.protocol_version || left.context.state != right.context.state ||
        left.context.direction != right.context.direction || left.packet.identifier != right.packet.identifier) {
        output << "Named-field comparison skipped: packet context or ID differs. Byte offsets alone do not identify equivalent fields.\n";
        return;
    }
    const auto left_decode = decode_packet_structure({left.packet.identifier, *left.packet.payload}, left.context);
    const auto right_decode = decode_packet_structure({right.packet.identifier, *right.packet.payload}, right.context);
    if (left_decode.status != StructuredDecodeStatus::Complete || right_decode.status != StructuredDecodeStatus::Complete) {
        output << "Named-field comparison unavailable: left=" << decode_status(left_decode.status) << ", right=" << decode_status(right_decode.status) << ".\n";
        if (!left_decode.message.empty()) {
            output << "Left decode: " << display(left_decode.message) << '\n';
        }
        if (!right_decode.message.empty()) {
            output << "Right decode: " << display(right_decode.message) << '\n';
        }
        return;
    }

    map<string, const PacketField*> left_fields;
    map<string, const PacketField*> right_fields;
    if (!collect_leaf_fields(left_decode.fields, "", left_fields) || !collect_leaf_fields(right_decode.fields, "", right_fields)) {
        output << "Named-field comparison unavailable: ambiguous field paths.\n";
        return;
    }
    std::set<string> paths;
    for (const auto& [path, field] : left_fields) {
        paths.insert(path);
    }
    for (const auto& [path, field] : right_fields) {
        paths.insert(path);
    }

    size_t changes = 0;
    output << "Named fields (left -> right; at most 32 changes shown):\n";
    for (const auto& path : paths) {
        const PacketField* before = find_field(left_fields, path);
        const PacketField* after = find_field(right_fields, path);
        const bool same_value = before && after && before->type == after->type && before->value == after->value;
        if (same_value && same_encoding(*before, *after, *left.packet.payload, *right.packet.payload)) {
            continue;
        }
        ++changes;
        if (changes > MAXIMUM_DISPLAYED_FIELD_CHANGES) {
            continue;
        }
        output << display(path) << ": ";
        print_field(output, before);
        output << " -> ";
        print_field(output, after);
        if (same_value) {
            output << " (encoding changed; displayed values are equal)";
        }
        output << '\n';
    }
    output << changes << " changed fields. Packed fields may overlap.\n";
}

expected<uint64_t, string> parse_line_number(string_view text) {
    if (text.empty()) {
        return unexpected("Line numbers must be positive decimal integers");
    }
    uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !value) {
        return unexpected("Line numbers must be positive decimal integers");
    }
    return value;
}

expected<CapturePayloadSelection, string> parse_selection(string_view text) {
    if (text == "original") {
        return CapturePayloadSelection::Original;
    }
    if (text == "result") {
        return CapturePayloadSelection::Result;
    }
    if (text == "replacement") {
        return CapturePayloadSelection::Replacement;
    }
    return unexpected("Comparison payload must be original, result or replacement");
}

expected<CapturedPacketSnapshot, string> load_snapshot(string_view path, uint64_t line, CapturePayloadSelection variant) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::path(path), error)) {
        return unexpected("Capture path must be a readable regular file");
    }
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) {
        return unexpected("Cannot open capture file");
    }
    const auto record = read_capture_line(input, line);
    if (!record) {
        return unexpected(record.error());
    }
    return snapshot_capture_packet(*record, variant, string(path), line);
}

void print_missing_payloads(ostringstream& output, const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    string_view missing = "both payloads";
    if (left.packet.payload) {
        missing = "right payload";
    } else if (right.packet.payload) {
        missing = "left payload";
    }
    output << "Byte and named-field comparison unavailable: " << missing << " were not recorded.\n";
    if (left.packet.payload_size == right.packet.payload_size) {
        output << "Equal recorded lengths do not establish byte equality.\n";
    } else {
        output << "Recorded payload lengths differ.\n";
    }
}

}

expected<CapturedPacketSnapshot, string> snapshot_capture_packet(const CaptureRecord& record, CapturePayloadSelection variant, string source, uint64_t line) {
    if (variant == CapturePayloadSelection::Any) {
        return unexpected("Select one payload variant for comparison");
    }
    const CapturedPacket* packet = capture_payload(record, variant);
    if (!packet) {
        return unexpected("Selected " + string(capture_payload_name(variant)) + " packet variant is absent from this record");
    }
    const uint64_t timestamp = record.fields["timestamp_unix_us"].get<uint64_t>();
    return CapturedPacketSnapshot{move(source), line, record.session, record.sequence, timestamp, record.context, variant, *packet};
}

string compare_captured_packets(const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    ostringstream output;
    output << "CAPTURED PACKET COMPARISON | read-only snapshots\n";
    identify(output, "Left / baseline", left);
    identify(output, "Right / selected", right);
    if (!left.packet.payload || !right.packet.payload) {
        print_missing_payloads(output, left, right);
        return output.str();
    }
    output << "Byte differences (left -> right, payload-relative; positional comparison, not insertion alignment):\n";
    output << compare_packet_payloads(*left.packet.payload, *right.packet.payload, "left", "right") << '\n';
    compare_fields(output, left, right);
    return output.str();
}

int run_capture_comparison(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << HELP;
        return 0;
    }
    if (arguments.size() < 4) {
        errors << HELP;
        return 1;
    }
    const auto left_line = parse_line_number(arguments[1]);
    const auto right_line = parse_line_number(arguments[3]);
    if (!left_line || !right_line) {
        errors << "Line numbers must be positive decimal integers.\n";
        return 1;
    }
    auto left_variant = CapturePayloadSelection::Original;
    auto right_variant = CapturePayloadSelection::Original;
    for (size_t index = 4; index < arguments.size(); index += 2) {
        if (index + 1 == arguments.size()) {
            errors << "Missing payload variant.\n";
            return 1;
        }
        const auto value = parse_selection(arguments[index + 1]);
        if (!value) {
            errors << value.error() << '\n';
            return 1;
        }
        if (arguments[index] == "--left-payload") {
            left_variant = *value;
        } else if (arguments[index] == "--right-payload") {
            right_variant = *value;
        } else {
            errors << "Unknown comparison option.\n";
            return 1;
        }
    }
    const auto left = load_snapshot(arguments[0], *left_line, left_variant);
    if (!left) {
        errors << "Left line " << *left_line << ": " << display(left.error()) << '\n';
        return 1;
    }
    const auto right = load_snapshot(arguments[2], *right_line, right_variant);
    if (!right) {
        errors << "Right line " << *right_line << ": " << display(right.error()) << '\n';
        return 1;
    }
    output << compare_captured_packets(*left, *right);
    return 0;
}

}
