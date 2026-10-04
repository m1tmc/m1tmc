#include "capture/CaptureInspection.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <sstream>
#include <stdexcept>

namespace {

using m1tmc::CaptureInspectionOptions;
using m1tmc::CapturePayloadMode;
using m1tmc::CaptureRecord;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEventSource;
using m1tmc::PlayPacketTransformResult;
using m1tmc::ProtocolState;
using m1tmc::inspect_capture;
using m1tmc::parse_capture_inspection_options;
using m1tmc::parse_capture_record;
using m1tmc::read_capture;
using m1tmc::serialize_play_packet_event_json;
using nlohmann::json;
using std::byte;
using std::istringstream;
using std::ostringstream;
using std::runtime_error;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

constexpr PacketContext C2S{772, ProtocolState::Play, PacketDirection::ClientToServer};

void require(bool condition, const string& message) {
    if (!condition) throw runtime_error(message);
}

json fixture() {
    PlayPacketEventSource source;
    auto event = source.make_event({52, {byte{0}, byte{5}}}, C2S, {}, false);
    event.session_id = "run-1";
    return json::parse(serialize_play_packet_event_json(event));
}

void test_serializer_round_trip() {
    PlayPacketEventSource source;
    auto event = source.make_event({52, {byte{0}, byte{5}}}, C2S, {}, false);
    for (const auto mode : {CapturePayloadMode::Full, CapturePayloadMode::Metadata}) {
        auto record = parse_capture_record(serialize_play_packet_event_json(event, mode));
        require(record.has_value() && record->result_is_original, "Pass must resolve its original reference.");
        require(record->original->payload.has_value() == (mode == CapturePayloadMode::Full), "Missing metadata bytes must remain distinct from an empty payload.");
        event.transform = PlayPacketTransformResult::modify({53, event.original.payload});
        record = parse_capture_record(serialize_play_packet_event_json(event, mode));
        require(record.has_value() && record->result && record->result->identifier == 53, "An ID-only modification must retain the result identifier.");
        if (mode == CapturePayloadMode::Full) require(record->result->payload == record->original->payload, "payload_ref must resolve to exact original bytes.");
        event.transform = PlayPacketTransformResult::modify({52, {byte{0}, byte{8}}});
        record = parse_capture_record(serialize_play_packet_event_json(event, mode));
        require(record.has_value() && record->result->payload_size == 2, "Changed result bytes must parse independently.");
        event.transform = PlayPacketTransformResult::drop();
        record = parse_capture_record(serialize_play_packet_event_json(event, mode));
        require(record.has_value() && !record->result && !record->result_is_original, "Drop must not invent output bytes.");
        event.transform = PlayPacketTransformResult::pass();
    }
    event.injected = true;
    require(parse_capture_record(serialize_play_packet_event_json(event)).has_value(), "Injection queue records must parse.");
    const auto delivery = source.make_delivery_event(event.sequence, C2S, 52, true, "");
    require(parse_capture_record(serialize_play_packet_event_json(delivery)).has_value(), "Injection write receipts must parse.");
    auto held = source.make_interception_event(C2S, 52, event.sequence, "forward_edited", 2, 10);
    held.interception->replacement = MinecraftPacket{52, {byte{0}, byte{8}}};
    for (const auto mode : {CapturePayloadMode::Full, CapturePayloadMode::Metadata}) {
        const auto record = parse_capture_record(serialize_play_packet_event_json(held, mode));
        require(record.has_value() && record->replacement && record->replacement->payload_size == 2, "Interception replacements must parse in both modes.");
    }
    const auto receipt = source.make_delivery_event(held.sequence, C2S, 52, false, "cancelled", event.sequence);
    require(parse_capture_record(serialize_play_packet_event_json(receipt)).has_value(), "Release receipts must preserve both identities.");
    const auto empty = source.make_event({0x7fff, {}}, C2S, {}, false);
    const auto empty_record = parse_capture_record(serialize_play_packet_event_json(empty));
    require(empty_record && empty_record->original->payload && empty_record->original->payload->empty(), "Recorded empty bytes are present, not metadata-only.");
}

void test_invalid_records() {
    const auto base = fixture();
    for (const auto& [key, value] : vector<std::pair<string, json>>{{"schema_version", 4}, {"sequence", -1}, {"sequence", 1.5}, {"protocol", 4294967295ULL}, {"direction", "sideways"}, {"state", "login"}, {"event", "future_event"}, {"payload_mode", "guess"}}) {
        auto bad = base; bad[key] = value;
        require(!parse_capture_record(bad.dump()), "Invalid header must be rejected: " + key);
    }
    auto bad = base; bad["original"]["payload_hex"] = "000";
    require(!parse_capture_record(bad.dump()), "Odd hexadecimal input must be rejected.");
    bad = base; bad["original"]["payload_hex"] = "00xz";
    require(!parse_capture_record(bad.dump()), "Invalid hexadecimal characters must be rejected.");
    bad = base; bad["original"]["payload_size"] = 3;
    require(!parse_capture_record(bad.dump()), "Payload length mismatches must be rejected.");
    bad = base; bad["result"] = {{"ref", "missing"}};
    require(!parse_capture_record(bad.dump()), "Unknown references must not become empty packets.");
    bad = base; bad["result"] = {{"id", 53}, {"payload_size", 3}, {"payload_ref", "original.payload_hex"}};
    require(!parse_capture_record(bad.dump()), "Payload references must match the declared size.");
    bad = base; bad["original"].erase("payload_hex");
    require(!parse_capture_record(bad.dump()), "Full captures require actual bytes.");
    bad = base; bad["transform"]["action"] = "drop";
    require(!parse_capture_record(bad.dump()), "Drop cannot contain an outgoing result.");
    require(!parse_capture_record("{\"schema_version\":3") && !parse_capture_record("[]"), "Truncated and non-object records must fail.");
    require(!parse_capture_record(string(70, '[') + "0" + string(70, ']')), "Excessive nesting must be bounded.");
}

void test_stream_recovery() {
    const auto valid = fixture().dump();
    istringstream input(valid + "\r\n{broken}\n" + string(m1tmc::CAPTURE_LINE_LIMIT + 1, ' ') + "\n" + valid);
    vector<uint64_t> lines;
    vector<uint64_t> invalid;
    const auto stats = read_capture(input, [&](const CaptureRecord&, uint64_t line) { lines.push_back(line); }, [&](uint64_t line, string_view) { invalid.push_back(line); });
    require(stats.records == 2 && stats.invalid == 2 && stats.lines == 4 && !stats.io_error, "Streaming must recover after malformed and oversized lines, including a final record without newline.");
    require(lines == vector<uint64_t>{1, 4} && invalid == vector<uint64_t>{2, 3}, "Diagnostics must use physical file line numbers.");
    istringstream truncated(valid + "\n{unfinished");
    const auto truncated_stats = read_capture(truncated, [](const CaptureRecord&, uint64_t) {}, [](uint64_t, string_view) {});
    require(truncated_stats.records == 1 && truncated_stats.invalid == 1, "A damaged final record must not discard preceding records.");
}

void test_result_filters_and_lifecycle() {
    PlayPacketEventSource source;
    auto event = source.make_event({0x7fff, {byte{0xff}}}, C2S, {}, false);
    event.transform = PlayPacketTransformResult::modify({52, {byte{0}, byte{8}}});
    event.dropped_events_before = 3;
    const auto receipt = source.make_delivery_event(17, C2S, 52, false, "cancelled", 12);
    istringstream input(serialize_play_packet_event_json(event) + "\n" + serialize_play_packet_event_json(receipt));
    CaptureInspectionOptions options; options.identifier = 52; options.details = true;
    ostringstream output, errors;
    require(inspect_capture(input, options, output, errors) == 0, "Result ID filters and lifecycle records must be readable together.");
    require(output.str().contains("2 matched") && output.str().contains("slot: 8") && output.str().contains("release_sequence=17") && output.str().contains("held_sequence=12"), "Result ID matching must retain original context and release correlation.");
    require(output.str().contains("Reported event loss: 3") && output.str().contains("not Minecraft acceptance"), "Analysis must preserve observed loss and socket-only delivery semantics.");
    auto unknown = fixture(); unknown["protocol"] = 9999;
    istringstream unsupported(unknown.dump()); output.str("");
    require(inspect_capture(unsupported, options, output, errors) == 0 && output.str().contains("Hex: 0005") && !output.str().contains("slot: 5"), "Unsupported protocols must retain bytes without applying the protocol-772 codec.");
}

void test_offline_queries() {
    auto first = fixture();
    auto other = first; other["session_id"] = "run-2";
    auto metadata = first; metadata["sequence"] = 2; metadata["payload_mode"] = "metadata"; metadata["original"].erase("payload_hex");
    const auto capture = first.dump() + "\n" + other.dump() + "\n" + metadata.dump() + "\n";
    const vector<string_view> arguments{"capture.jsonl", "--session", "run-1", "--packet", "0x34", "--direction", "c2s", "--details", "--offset", "1", "--limit", "1"};
    const auto options = parse_capture_inspection_options(arguments);
    require(options.has_value(), "Offline filter options must parse.");
    istringstream input(capture); ostringstream output, errors;
    require(inspect_capture(input, *options, output, errors) == 0 && errors.str().empty(), "Valid offline inspection must succeed.");
    require(output.str().contains("line=3") && output.str().contains("2 matched, 1 shown") && output.str().contains("Payload not recorded"), "Pagination must apply after filtering and identify missing bytes.");
    require(!output.str().contains("slot: 5"), "Metadata must not be presented as decoded bytes.");
    CaptureInspectionOptions detail; detail.session = "run-1"; detail.sequence = 1; detail.details = true;
    istringstream full(capture); output.str("");
    require(inspect_capture(full, detail, output, errors) == 0 && output.str().contains("slot: 5") && output.str().contains("Hex: 0005"), "Full offline payloads must use the existing typed/structural inspector.");
    CaptureInspectionOptions sessions; sessions.sessions = true;
    istringstream list(capture); output.str("");
    require(inspect_capture(list, sessions, output, errors) == 0 && output.str().contains("run-1 records=2") && output.str().contains("run-2 records=1"), "Appended sessions must retain independent identities.");
    for (const auto& args : vector<vector<string_view>>{{"f", "--sequence", "1"}, {"f", "--limit", "0"}, {"f", "--limit", "1001"}, {"f", "--packet", "0xzz"}, {"f", "--offset", "-1"}, {"f", "--unknown", "x"}, {"f", "--session"}}) require(!parse_capture_inspection_options(args), "Invalid or ambiguous arguments must be rejected.");
    auto escaped = first; escaped["session_id"] = "bad\x1b[2J";
    istringstream terminal(escaped.dump() + "\n{broken}"); output.str(""); errors.str("");
    require(inspect_capture(terminal, {}, output, errors) == 2, "Damaged capture must return an incomplete-analysis status.");
    require(output.str().find('\x1b') == string::npos && output.str().contains("\\x1b"), "Recorded strings must not inject terminal control sequences.");
}

}

int main() {
    test_serializer_round_trip();
    test_invalid_records();
    test_stream_recovery();
    test_offline_queries();
    test_result_filters_and_lifecycle();
}
