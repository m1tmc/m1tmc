// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureComparison.hpp"

#include "control/PacketInspection.hpp"
#include "ui/localization/Localization.hpp"

#include <charconv>
#include <fstream>
#include <sstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_FIELD_DISPLAY_CHARACTERS = 256;

string display(string_view value) {
    string bounded(value.substr(0, MAXIMUM_FIELD_DISPLAY_CHARACTERS));

    if (value.size() > MAXIMUM_FIELD_DISPLAY_CHARACTERS) {
        bounded += "...";
    }

    return json(bounded).dump(-1, ' ', true, json::error_handler_t::replace);
}

void identify(ostringstream& output, string_view label, const CapturedPacketSnapshot& snapshot) {
    output << community_messages().text(label, {
        {"source", display(snapshot.source)},
        {"line", std::to_string(snapshot.line)},
        {"session", display(snapshot.session)},
        {"sequence", std::to_string(snapshot.sequence)},
        {"variant", capture_payload_name(snapshot.variant)}
    });
    output << "  protocol=" << snapshot.context.protocol_version << ' ' << (snapshot.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c")
           << " id=0x" << std::hex << snapshot.packet.identifier << std::dec << " name=" << packet_name({snapshot.packet.identifier, {}}, snapshot.context)
           << " payload_bytes=" << snapshot.packet.payload_size << (snapshot.packet.payload ? " full" : " metadata-only")
           << " timestamp_unix_us=" << snapshot.timestamp << '\n';
}

expected<uint64_t, string> parse_line_number(string_view text) {
    if (text.empty()) {
        return unexpected(community_messages().text("cli.compare.line_number"));
    }

    uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);

    if (parsed.ec != std::errc{} ||
        parsed.ptr != text.data() + text.size() ||
        !value) {
        return unexpected(community_messages().text("cli.compare.line_number"));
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

    return unexpected(community_messages().text("cli.compare.payload"));
}

expected<CapturedPacketSnapshot, string> load_snapshot(string_view path, uint64_t line, CapturePayloadSelection variant) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::path(path), error)) {
        return unexpected(json(community_messages().text("cli.compare.path")).dump());
    }

    std::ifstream input(std::filesystem::path(path), std::ios::binary);

    if (!input) {
        return unexpected(json(community_messages().text("cli.compare.open")).dump());
    }

    const auto record = read_capture_line(input, line);

    if (!record) {
        return unexpected(display(record.error()));
    }

    auto snapshot = snapshot_capture_packet(*record, variant, string(path), line);

    if (!snapshot) {
        return unexpected(json(snapshot.error()).dump());
    }

    return snapshot;
}

void print_missing_payloads(ostringstream& output, const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    string missing = community_messages().text("cli.compare.missing_both");

    if (left.packet.payload) {
        missing = community_messages().text("cli.compare.missing_right");
    } else if (right.packet.payload) {
        missing = community_messages().text("cli.compare.missing_left");
    }

    output << missing;

    if (left.packet.payload_size == right.packet.payload_size) {
        output << community_messages().text("cli.compare.equal_lengths");
    } else {
        output << community_messages().text("cli.compare.lengths");
    }
}

}

expected<CapturedPacketSnapshot, string> snapshot_capture_packet(const CaptureRecord& record, CapturePayloadSelection variant, string source, uint64_t line) {
    if (variant == CapturePayloadSelection::Any) {
        return unexpected(community_messages().text("cli.compare.variant"));
    }

    const CapturedPacket* packet = capture_payload(record, variant);

    if (!packet) {
        return unexpected(community_messages().text("cli.compare.absent", {{"variant", capture_payload_name(variant)}}));
    }

    const uint64_t timestamp = record.fields["timestamp_unix_us"].get<uint64_t>();
    return CapturedPacketSnapshot{move(source), line, record.session, record.sequence, timestamp, record.context, variant, *packet};
}

string compare_captured_packets(const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right) {
    ostringstream output;
    output << community_messages().text("cli.compare.title");
    identify(output, "cli.compare.left", left);
    identify(output, "cli.compare.right", right);

    if (!left.packet.payload || !right.packet.payload) {
        print_missing_payloads(output, left, right);
        return output.str();
    }

    output << community_messages().text("cli.compare.bytes");
    output << compare_packet_payloads(*left.packet.payload, *right.packet.payload, "left", "right") << '\n';
    output << compare_packet_fields({left.packet.identifier, *left.packet.payload}, left.context, {right.packet.identifier, *right.packet.payload}, right.context);

    return output.str();
}

int run_capture_comparison(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << community_messages().text("cli.compare.help");
        return 0;
    }

    if (arguments.size() < 4) {
        errors << community_messages().text("cli.compare.help");
        return 1;
    }

    const auto left_line = parse_line_number(arguments[1]);
    const auto right_line = parse_line_number(arguments[3]);

    if (!left_line || !right_line) {
        errors << community_messages().text("cli.compare.line_numbers");
        return 1;
    }

    auto left_variant = CapturePayloadSelection::Original;
    auto right_variant = CapturePayloadSelection::Original;

    for (size_t index = 4; index < arguments.size(); index += 2) {
        if (index + 1 == arguments.size()) {
            errors << community_messages().text("cli.compare.missing");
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
            errors << community_messages().text("cli.compare.option");
            return 1;
        }
    }

    const auto left = load_snapshot(arguments[0], *left_line, left_variant);

    if (!left) {
        errors << community_messages().text("cli.compare.left_error", {
            {"line", std::to_string(*left_line)},
            {"reason", left.error()}
        });
        return 1;
    }

    const auto right = load_snapshot(arguments[2], *right_line, right_variant);

    if (!right) {
        errors << community_messages().text("cli.compare.right_error", {
            {"line", std::to_string(*right_line)},
            {"reason", right.error()}
        });
        return 1;
    }

    output << compare_captured_packets(*left, *right);

    return 0;
}

}
