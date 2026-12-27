// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "capture/CaptureComparison.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::CapturePayloadSelection;
using m1tmc::compare_captured_packets;
using m1tmc::parse_capture_record;
using m1tmc::read_capture_line;
using m1tmc::run_capture_comparison;
using m1tmc::snapshot_capture_packet;
using nlohmann::json;
using std::string;
using std::string_view;
using std::vector;

json packet(string hex = "0005") {
    return {
        {"schema_version", 3},
        {"payload_mode", "full"},
        {"event", "play_packet_processed"},
        {"session_id", "session"},
        {"sequence", 1},
        {"timestamp_unix_us", 100},
        {"elapsed_us", 10},
        {"dropped_events_before", 0},
        {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8},
        {"state", "play"},
        {"direction", "client_to_server"},
        {"processing_status", "ok"},
        {"transform", {{"action", "pass"}, {"rules", json::array()}}},
        {"original", {{"id", 52}, {"payload_size", hex.size() / 2}, {"payload_hex", hex}}},
        {"result", {{"ref", "original"}}}
    };
}

void test_comparison() {
    auto left_record = parse_capture_record(packet().dump());
    auto right_record = parse_capture_record(packet("0008").dump());
    auto left = snapshot_capture_packet(*left_record, CapturePayloadSelection::Original, "left", 1);
    const auto right = snapshot_capture_packet(*right_record, CapturePayloadSelection::Result, "right", 3);

    require(left && right, "Both selected packet variants must resolve.");

    const auto changed = compare_captured_packets(*left, *right);

    require(
        changed.contains("offset 1: 05 -> 08") &&
        changed.contains("1 changed field.") &&
        changed.contains("slotId"),
        "Same-context packet comparison must expose byte and named-field changes."
    );
    require(changed.contains("left=2 B, right=2 B") && changed.contains("variant=result"), "Comparison must identify both sides and variants.");

    const auto equal = compare_captured_packets(*left, *left);

    require(equal.contains("0 differing byte positions") && equal.contains("0 changed fields"), "Equal full payloads must compare equal.");

    (*left_record->original->payload)[1] = std::byte{1};

    require((*left->packet.payload)[1] == std::byte{5}, "Pinned snapshots must own immutable payload copies.");

    auto other_context = *right;
    other_context.context.protocol_version = 9999;

    require(compare_captured_packets(*left, other_context).contains("packet context or ID differs"), "Different protocol versions must not align named fields.");

    auto opaque_left = *left;
    auto opaque_right = *right;
    opaque_left.packet.identifier = opaque_right.packet.identifier = 32767;

    require(compare_captured_packets(opaque_left, opaque_right).contains("left=unknown, right=unknown"), "Unknown layouts must remain valid byte comparisons without fabricated fields.");

    auto metadata = packet();
    metadata["payload_mode"] = "metadata";
    metadata["original"].erase("payload_hex");

    const auto meta_record = parse_capture_record(metadata.dump());
    const auto meta = snapshot_capture_packet(*meta_record, CapturePayloadSelection::Original, "metadata", 1);
    const auto missing = compare_captured_packets(*meta, *left);

    require(
        missing.contains("The left payload bytes were not recorded") &&
        missing.contains("Equal lengths do not guarantee identical bytes") &&
        !missing.contains("0 differing"),
        "Metadata equality must never imply byte equality."
    );

    auto drop = packet();
    drop["transform"]["action"] = "drop";
    drop["result"] = nullptr;

    const auto dropped = parse_capture_record(drop.dump());

    require(!snapshot_capture_packet(*dropped, CapturePayloadSelection::Result, "drop", 1), "Absent dropped results must not become empty payloads.");
    require(!snapshot_capture_packet(*left_record, CapturePayloadSelection::Any, "ambiguous", 1), "Comparison requires a specific variant.");

    left->source = "bad\x1b[2J";
    left->session = "session\nforged";

    const auto escaped = compare_captured_packets(*left, *right);

    require(escaped.find('\x1b') == string::npos && escaped.contains("\\u001b"), "Captured labels must not inject terminal controls.");
}

void test_variable_fields() {
    auto source = parse_capture_record(packet().dump());
    auto left = *snapshot_capture_packet(*source, CapturePayloadSelection::Original, "left", 1);
    left.packet.identifier = 0x2f;
    left.packet.payload = vector<std::byte>(130, std::byte{'a'});
    (*left.packet.payload)[0] = std::byte{0x80};
    (*left.packet.payload)[1] = std::byte{0x01};
    left.packet.payload_size = 130;

    auto right = left;
    right.packet.payload->back() = std::byte{'b'};

    const auto text = compare_captured_packets(left, right);

    require(text.contains("1 changed field.") && text.contains("encoding changed"), "String changes beyond the displayed preview must remain visible.");

    left.context.direction = m1tmc::PacketDirection::ServerToClient;
    left.packet.identifier = 0x46;
    left.packet.payload = vector<std::byte>{std::byte{2}, std::byte{1}, std::byte{2}};
    left.packet.payload_size = 3;
    right = left;
    right.packet.payload = vector<std::byte>{std::byte{2}, std::byte{0xac}, std::byte{2}, std::byte{2}};
    right.packet.payload_size = 4;

    const auto shifted = compare_captured_packets(left, right);

    require(
        shifted.contains("1 changed field.") &&
        shifted.contains("entityIds[0]") &&
        !shifted.contains("entityIds[1]"),
        "Variable-width values must not mark shifted unchanged fields as changed."
    );
}

void test_selected_lines() {
    const auto valid = packet().dump();
    std::istringstream input("{broken}\r\n" + valid);

    require(read_capture_line(input, 2).has_value(), "Physical line selection must accept a final record without newline and skip unrelated damage.");

    std::istringstream invalid("{broken}\n" + valid);

    require(!read_capture_line(invalid, 1), "Malformed selected records must fail.");

    std::istringstream missing(valid + "\n");

    require(!read_capture_line(missing, 2), "Trailing newline must not create a phantom record.");

    std::istringstream large(string(m1tmc::CAPTURE_LINE_LIMIT + 1, 'x') + "\n" + valid);

    require(read_capture_line(large, 2).has_value(), "Unselected oversized lines must be skipped without retaining them.");

    std::istringstream oversized(string(m1tmc::CAPTURE_LINE_LIMIT + 1, 'x'));

    require(!read_capture_line(oversized, 1), "Selected records must obey the reader size limit.");
}

void test_command() {
    const auto path = std::filesystem::temp_directory_path() / ("m1tmc-comparison-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".jsonl");

    struct Cleanup {
        std::filesystem::path path;

        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove(path, error);
        }

    } cleanup{path};

    {
        std::ofstream file(path);
        file << packet().dump() << '\n'
             << packet("0008").dump();
    }

    const auto name = path.string();
    const vector<string_view> args{name, "1", name, "2", "--right-payload", "result"};
    std::ostringstream output;
    std::ostringstream errors;

    require(
        run_capture_comparison(args, output, errors) == 0 &&
        errors.str().empty() &&
        output.str().contains("1 changed field."),
        "CLI comparison must select and decode physical records."
    );

    for (const auto& invalid : vector<vector<string_view>>{
        {name, "0", name, "2"},
        {name, "1", name, "3"},
        {name, "1", name, "2", "--left-payload", "any"},
        {name, "1", name, "2", "--right-payload", "replacement"},
        {name, "1", name, "2", "--wrong", "result"}
    }) {
        require(run_capture_comparison(invalid, output, errors) == 1, "Invalid comparison selections must return errors.");
    }
}

}

int main() {
    return m1tmc::test::run([&] {
        test_comparison();
        test_variable_fields();
        test_selected_lines();
        test_command();
        return 0;
    });
}
