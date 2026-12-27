// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "capture/CaptureInspection.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <limits>
#include <sstream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::CaptureInspectionOptions;
using m1tmc::CapturePayloadMode;
using m1tmc::CaptureRecord;
using m1tmc::inspect_capture;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::parse_capture_inspection_options;
using m1tmc::parse_capture_record;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using m1tmc::read_capture;
using m1tmc::serialize_play_packet_event_json;
using nlohmann::json;
using std::byte;
using std::istringstream;
using std::ostringstream;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

constexpr PacketContext C2S{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

json fixture() {
    PlayPacketEventSource source;
    auto event = source.make_event({52, {byte{0}, byte{5}}}, C2S);
    event.session_id = "run-1";

    return json::parse(serialize_play_packet_event_json(event));
}

string legacy_modified_capture(const m1tmc::PlayPacketEvent& event, CapturePayloadMode mode = CapturePayloadMode::Full) {
    auto record = json::parse(serialize_play_packet_event_json(event, mode));
    record["transform"] = {{"action", "modify"}, {"rules", json::array({{{"rule", "legacy_fixture"}, {"action", "modify"}}})}};
    record["result"] = {{"id", 52}, {"name", "held_item_slot"}, {"payload_size", 2}};

    if (mode == CapturePayloadMode::Full) {
        record["result"]["decoded"] = {{"slot", 8}};
        record["result"]["payload_hex"] = "0008";
    }

    return record.dump();
}

void test_serializer_round_trip() {
    PlayPacketEventSource source;
    auto event = source.make_event({52, {byte{0}, byte{5}}}, C2S);

    for (const auto mode : {CapturePayloadMode::Full, CapturePayloadMode::Metadata}) {
        const auto record = parse_capture_record(serialize_play_packet_event_json(event, mode));

        require(
            record &&
            record->result_is_original &&
            record->original->payload.has_value() == (mode == CapturePayloadMode::Full),
            "Pass must preserve bytes or explicitly declare metadata-only capture."
        );

        auto legacy = json::parse(legacy_modified_capture(event, mode));
        const auto modified = parse_capture_record(legacy.dump());

        require(
            modified &&
            modified->result->identifier == 52 &&
            modified->result->payload_size == 2,
            "Previously saved modified captures must remain readable."
        );

        legacy["result"]["id"] = 53;

        if (mode == CapturePayloadMode::Full) {
            legacy["result"].erase("payload_hex");
            legacy["result"]["payload_ref"] = "original.payload_hex";
        }

        const auto referenced = parse_capture_record(legacy.dump());

        require(
            referenced &&
            referenced->result->identifier == 53 &&
            referenced->result->payload == referenced->original->payload,
            "Historical payload references must resolve without the old transform engine."
        );

        legacy["transform"]["action"] = "drop";
        legacy["result"] = nullptr;
        const auto dropped = parse_capture_record(legacy.dump());

        require(
            dropped &&
            !dropped->result &&
            !dropped->result_is_original,
            "Historical drop captures must not invent bytes."
        );
    }

    event.injected = true;

    require(parse_capture_record(serialize_play_packet_event_json(event)).has_value(), "Injection queue records must parse.");

    const auto delivery = source.make_delivery_event(event.sequence, C2S, 52, true, "");

    require(parse_capture_record(serialize_play_packet_event_json(delivery)).has_value(), "Injection write receipts must parse.");

    auto held = source.make_interception_event(C2S, 52, event.sequence, "forward_edited", 2, 10);
    held.interception->replacement = MinecraftPacket{52, {byte{0}, byte{8}}};

    for (const auto mode : {CapturePayloadMode::Full, CapturePayloadMode::Metadata}) {
        const auto record = parse_capture_record(serialize_play_packet_event_json(held, mode));

        require(
            record &&
            record->replacement &&
            record->replacement->payload_size == 2,
            "Actual interception replacements must remain readable in both capture modes."
        );
    }

    const auto receipt = source.make_delivery_event(held.sequence, C2S, 52, false, "cancelled", event.sequence);

    require(parse_capture_record(serialize_play_packet_event_json(receipt)).has_value(), "Release receipts must preserve both identities.");

    const auto empty = source.make_event({0x7fff, {}}, C2S);
    const auto empty_record = parse_capture_record(serialize_play_packet_event_json(empty));

    require(
        empty_record &&
        empty_record->original->payload &&
        empty_record->original->payload->empty(),
        "Recorded empty bytes are present, not metadata-only."
    );

    for (const auto state : {ProtocolState::Handshake, ProtocolState::Status, ProtocolState::Login, ProtocolState::Configuration, ProtocolState::Play}) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const auto observed = source.make_received_event({32767, {byte{0}, byte{255}}}, {772, state, direction});
            const auto record = parse_capture_record(serialize_play_packet_event_json(observed));

            require(
                record &&
                record->context.state == state &&
                record->context.direction == direction &&
                record->context.protocol_version == 772 &&
                record->original->payload == observed.original.payload &&
                record->session == source.identity(),
                "The shared capture reader must preserve non-Play context, identity and exact local observation bytes."
            );

            const auto metadata = parse_capture_record(serialize_play_packet_event_json(observed, CapturePayloadMode::Metadata));

            require(
                metadata &&
                !metadata->original->payload &&
                metadata->original->payload_size == 2 &&
                metadata->context.state == state,
                "Metadata-only records must retain their state without fabricating omitted payloads."
            );
        }
    }
}

void test_payloads_own_data_after_the_source_text_is_replaced() {
    auto text = fixture().dump();
    auto record = parse_capture_record(text);

    require(
        record &&
        record->original &&
        record->original->payload,
        "The ownership fixture must decode full captured payload bytes."
    );

    text.assign(text.size(), 'x');
    auto other = parse_capture_record(fixture().dump());

    require(other.has_value(), "A later parse must remain independent of the retained record.");

    record->fields.clear();

    require(record->original->payload == std::vector{byte{0}, byte{5}}, "Decoded bytes must remain owned after both the input text and retained JSON storage are replaced.");
}

void test_invalid_records() {
    const auto base = fixture();

    for (const auto& [key, value] : vector<std::pair<string, json>>{
        {"schema_version", 4},
        {"sequence", -1},
        {"sequence", 1.5},
        {"protocol", 4294967295ULL},
        {"direction", "sideways"},
        {"state", "unknown"},
        {"event", "future_event"},
        {"payload_mode", "guess"}
    }) {
        auto bad = base;
        bad[key] = value;

        require(!parse_capture_record(bad.dump()), "Invalid header must be rejected: " + key);
    }

    auto bad = base;
    bad["original"]["payload_hex"] = "000";

    require(!parse_capture_record(bad.dump()), "Odd hexadecimal input must be rejected.");

    bad = base;
    bad["original"]["payload_hex"] = "00xz";

    require(!parse_capture_record(bad.dump()), "Invalid hexadecimal characters must be rejected.");

    bad = base;
    bad["original"]["payload_size"] = 3;

    require(!parse_capture_record(bad.dump()), "Payload length mismatches must be rejected.");

    bad = base;
    bad["result"] = {{"ref", "missing"}};

    require(!parse_capture_record(bad.dump()), "Unknown references must not become empty packets.");

    bad = base;
    bad["result"] = {{"id", 53}, {"payload_size", 3}, {"payload_ref", "original.payload_hex"}};

    require(!parse_capture_record(bad.dump()), "Payload references must match the declared size.");

    bad = base;
    bad["original"].erase("payload_hex");

    require(!parse_capture_record(bad.dump()), "Full captures require actual bytes.");

    bad = base;
    bad["transform"]["action"] = "drop";

    require(!parse_capture_record(bad.dump()), "Drop cannot contain an outgoing result.");
    require(!parse_capture_record("{\"schema_version\":3") && !parse_capture_record("[]"), "Truncated and non-object records must fail.");
    require(!parse_capture_record(string(70, '[') + "0" + string(70, ']')), "Excessive nesting must be bounded.");
}

void test_stream_recovery() {
    const auto valid = fixture().dump();
    istringstream input(valid + "\r\n{broken}\n" + string(m1tmc::CAPTURE_LINE_LIMIT + 1, ' ') + "\n" + valid);
    vector<uint64_t> lines;
    vector<uint64_t> invalid;
    const auto stats =
        read_capture(input, [&](const CaptureRecord&, uint64_t line) {
            lines.push_back(line);
        },
            [&](uint64_t line, string_view) {
                invalid.push_back(line);
            });

    require(
        stats.records == 2 &&
        stats.invalid == 2 &&
        stats.lines == 4 &&
        !stats.io_error,
        "Streaming must recover after malformed and oversized lines, including a final record without newline."
    );
    require(lines == vector<uint64_t>{1, 4} && invalid == vector<uint64_t>{2, 3}, "Diagnostics must use physical file line numbers.");

    istringstream truncated(valid + "\n{unfinished");
    const auto truncated_stats = read_capture(truncated, [](const CaptureRecord&, uint64_t) {
    },
        [](uint64_t, string_view) {
        });

    require(truncated_stats.records == 1 && truncated_stats.invalid == 1, "A damaged final record must not discard preceding records.");

    istringstream with_null(valid + '\0' + "trailing bytes\n" + valid);
    const auto null_stats = read_capture(with_null, [](const CaptureRecord&, uint64_t) {
    },
        [](uint64_t, string_view) {
        });

    require(null_stats.records == 1 && null_stats.invalid == 1, "A null byte cannot hide invalid data before the next record.");
}

void test_result_filters_and_lifecycle() {
    PlayPacketEventSource source;
    auto event = source.make_event({0x7fff, {byte{0xff}}}, C2S);
    event.dropped_events_before = 3;
    const auto receipt = source.make_delivery_event(17, C2S, 52, false, "cancelled", 12);
    istringstream input(legacy_modified_capture(event) + "\n" + serialize_play_packet_event_json(receipt));
    CaptureInspectionOptions options;
    options.identifier = 52;
    options.details = true;
    ostringstream output;
    ostringstream errors;

    require(inspect_capture(input, options, output, errors) == 0, "Result ID filters and lifecycle records must be readable together.");
    require(
        output.str().contains("2 matched") &&
        output.str().contains("slotId: 8") &&
        output.str().contains("release_sequence=17") &&
        output.str().contains("held_sequence=12"),
        "Result ID matching must retain original context and release correlation."
    );
    require(output.str().contains("Reported event loss: 3") && output.str().contains("cannot confirm acceptance by Minecraft"), "Analysis must preserve observed loss and socket-only delivery semantics.");

    auto unknown = fixture();
    unknown["protocol"] = 9999;
    istringstream unsupported(unknown.dump());
    output.str("");

    require(
        inspect_capture(unsupported, options, output, errors) == 0 &&
        output.str().contains("Hex: 0005") &&
        !output.str().contains("slotId: 5"),
        "Unsupported protocols must retain bytes without applying the protocol-772 codec."
    );
}

void test_byte_search_and_statistics() {
    PlayPacketEventSource source;
    auto event = source.make_event({52, {byte{0}, byte{5}}}, C2S);
    const auto modified = parse_capture_record(legacy_modified_capture(event));
    const auto pattern = m1tmc::parse_capture_byte_pattern("00 08");

    require(pattern.has_value(), "Spaced byte pairs must parse.");

    const auto found = m1tmc::search_capture_bytes(*modified, *pattern, m1tmc::CapturePayloadSelection::Any);

    require(
        found.searchable &&
        found.match &&
        found.match->source == m1tmc::CapturePayloadSelection::Result &&
        found.match->offset == 0,
        "Search must find modified bytes in the result at a payload-relative offset."
    );
    require(!m1tmc::search_capture_bytes(*modified, *pattern, m1tmc::CapturePayloadSelection::Original).match, "Original-only search must not search changed output bytes.");

    const auto metadata = parse_capture_record(legacy_modified_capture(event, CapturePayloadMode::Metadata));

    require(!m1tmc::search_capture_bytes(*metadata, *pattern, m1tmc::CapturePayloadSelection::Any).searchable, "Metadata bytes must be reported unavailable, not as a searched nonmatch.");

    auto opaque = source.make_event({0x7fff, {byte{0}, byte{0}, byte{0}, byte{1}}}, C2S);
    const auto repeated = parse_capture_record(serialize_play_packet_event_json(opaque));
    const auto suffix = m1tmc::parse_capture_byte_pattern("000001");
    const auto suffix_match = m1tmc::search_capture_bytes(*repeated, *suffix, m1tmc::CapturePayloadSelection::Result);

    require(suffix_match.match && suffix_match.match->offset == 1, "Search must handle overlapping prefixes and original-result references.");

    for (const auto text : {"", "0", "0x00", "xz", "-"}) {
        require(!m1tmc::parse_capture_byte_pattern(text), "Invalid hex patterns must fail.");
    }

    require(!m1tmc::parse_capture_byte_pattern(string(514, '0')), "Patterns must be bounded to 256 bytes.");

    const auto compiled = m1tmc::make_capture_byte_pattern(suffix->bytes);

    require(compiled && m1tmc::search_capture_bytes(*repeated, *compiled, m1tmc::CapturePayloadSelection::Result).match->offset == 1, "Byte-input search patterns must reuse the same overlapping-prefix matcher as hexadecimal patterns.");
    require(
        m1tmc::make_capture_byte_pattern(vector<byte>(4096, byte{0})).has_value() &&
        !m1tmc::make_capture_byte_pattern(vector<byte>(4097, byte{0})) &&
        !m1tmc::make_capture_byte_pattern({}),
        "Programmatic byte patterns must remain explicitly bounded without weakening the CLI hexadecimal limit."
    );

    const auto delivery = source.make_delivery_event(event.sequence, C2S, 52, true, "");
    const auto receipt = parse_capture_record(serialize_play_packet_event_json(delivery));

    require(!m1tmc::search_capture_bytes(*receipt, *pattern, m1tmc::CapturePayloadSelection::Any).searchable, "Write receipts must not expose fabricated bytes.");

    auto held = source.make_interception_event(C2S, 52, 1, "forward_edited", 1, 2);
    held.interception->replacement = MinecraftPacket{52, {byte{0}, byte{8}}};
    const auto replacement = parse_capture_record(serialize_play_packet_event_json(held));

    require(m1tmc::search_capture_bytes(*replacement, *pattern, m1tmc::CapturePayloadSelection::Replacement).match.has_value(), "Edited interception replacements must be searchable independently.");

    const auto empty = parse_capture_record(serialize_play_packet_event_json(source.make_event({0x7fff, {}}, C2S)));

    require(m1tmc::search_capture_bytes(*empty, *pattern, m1tmc::CapturePayloadSelection::Any).searchable, "Recorded empty payloads are searchable nonmatches, not missing data.");

    m1tmc::CaptureAnalysis analysis;
    analysis.add(m1tmc::capture_observation(*modified));
    analysis.add(m1tmc::capture_observation(*metadata));
    analysis.add(m1tmc::capture_observation(*receipt));

    require(
        analysis.totals().received == 2 &&
        analysis.totals().bytes == 4 &&
        analysis.totals().metadata == 1 &&
        analysis.totals().modified == 2,
        "Statistics must count original packets once, excluding result bytes and receipts."
    );

    const auto groups = analysis.packet_groups(0, 1);

    require(
        analysis.group_count() == 1 &&
        groups.size() == 1 &&
        groups.front().identifier == 52 &&
        groups.front().totals.modified == 2 &&
        analysis.packet_groups(1, 1).empty() &&
        analysis.packet_groups(0, 0).empty(),
        "Typed statistics pages must preserve existing grouping, outcomes and exact page boundaries."
    );

    const auto capture = legacy_modified_capture(event) + "\n" + legacy_modified_capture(event, CapturePayloadMode::Metadata) + "\n" +
                         serialize_play_packet_event_json(delivery);
    const vector<string_view> args{"capture", "--stats", "--hex", "00 08", "--payload", "result"};
    const auto options = parse_capture_inspection_options(args);

    require(options.has_value(), "Stats and scoped search must combine.");

    istringstream input(capture);
    ostringstream output;
    ostringstream errors;

    require(inspect_capture(input, *options, output, errors) == 0, "Combined statistics/search query must succeed.");
    require(
        output.str().contains("received=1") &&
        output.str().contains("original_payload_bytes=2") &&
        output.str().contains("no searchable payload: 2"),
        "Filtered statistics and unavailable counts must be distinct."
    );

    for (const auto& invalid :
        vector<vector<string_view>>{{"f", "--stats", "--details"}, {"f", "--stats", "--sessions"}, {"f", "--hex", "0"}, {"f", "--payload", "result"}}) {
        require(!parse_capture_inspection_options(invalid), "Ambiguous analysis options must be rejected.");
    }

    m1tmc::CaptureAnalysis limited;

    for (int id = 0; id <= 4096; ++id) {
        limited.add({C2S, id, 2, 0, true});
    }

    require(limited.incomplete() && limited.totals().received == 4097, "Group limits must be explicit while overall totals remain complete.");
}

void test_offline_queries() {
    auto first = fixture();
    auto other = first;
    other["session_id"] = "run-2";
    auto metadata = first;
    metadata["sequence"] = 2;
    metadata["payload_mode"] = "metadata";
    metadata["original"].erase("payload_hex");
    const auto capture = first.dump() + "\n" + other.dump() + "\n" + metadata.dump() + "\n";
    const vector<string_view> arguments{
        "capture.jsonl",
        "--session",
        "run-1",
        "--packet",
        "0x34",
        "--direction",
        "c2s",
        "--details",
        "--offset",
        "1",
        "--limit",
        "1"
    };
    const auto options = parse_capture_inspection_options(arguments);

    require(options.has_value(), "Offline filter options must parse.");

    istringstream input(capture);
    ostringstream output;
    ostringstream errors;

    require(inspect_capture(input, *options, output, errors) == 0 && errors.str().empty(), "Valid offline inspection must succeed.");
    require(
        output.str().contains("line=3") &&
        output.str().contains("2 matched, 1 shown") &&
        output.str().contains("No payload was recorded"),
        "Pagination must apply after filtering and identify missing bytes."
    );
    require(!output.str().contains("slotId: 5"), "Metadata must not be presented as decoded bytes.");

    CaptureInspectionOptions detail;
    detail.session = "run-1";
    detail.sequence = 1;
    detail.details = true;
    istringstream full(capture);
    output.str("");

    require(
        inspect_capture(full, detail, output, errors) == 0 &&
        output.str().contains("slotId: 5") &&
        output.str().contains("Hex: 0005"),
        "Full offline payloads must use the existing typed/structural inspector."
    );

    CaptureInspectionOptions sessions;
    sessions.sessions = true;
    istringstream list(capture);
    output.str("");

    require(
        inspect_capture(list, sessions, output, errors) == 0 &&
        output.str().contains("run-1 records=2") &&
        output.str().contains("run-2 records=1"),
        "Appended sessions must retain independent identities."
    );

    for (const auto& args : vector<vector<string_view>>{{"f", "--sequence", "1"}, {"f", "--limit", "0"}, {"f", "--limit", "1001"}, {"f", "--packet", "0xzz"}, {"f", "--offset", "-1"}, {"f", "--unknown", "x"}, {"f", "--session"}}) {
        require(!parse_capture_inspection_options(args), "Invalid or ambiguous arguments must be rejected.");
    }

    auto escaped = first;
    escaped["session_id"] = "bad\x1b[2J";
    istringstream terminal(escaped.dump() + "\n{broken}");
    output.str("");
    errors.str("");

    require(inspect_capture(terminal, {}, output, errors) == 2, "Damaged capture must return an incomplete-analysis status.");
    require(output.str().find('\x1b') == string::npos && output.str().contains("\\x1b"), "Recorded strings must not inject terminal control sequences.");
}

void test_invalid_search_tables() {
    const auto record = parse_capture_record(fixture().dump());
    const auto parsed = m1tmc::parse_capture_byte_pattern("0005");

    require(record.has_value() && parsed.has_value(), "Search-table fixtures must parse.");

    for (const auto fallback : {std::size_t{1}, std::numeric_limits<std::size_t>::max()}) {
        auto pattern = *parsed;
        pattern.fallback[0] = fallback;
        const auto result = m1tmc::search_capture_bytes(*record, pattern, m1tmc::CapturePayloadSelection::Any);

        require(!result.searchable && !result.match, "Non-decreasing or out-of-range fallback entries must be rejected before searching.");
    }

    auto truncated = *parsed;
    truncated.fallback.pop_back();

    require(!m1tmc::search_capture_bytes(*record, truncated, m1tmc::CapturePayloadSelection::Any).match, "A fallback table must cover every pattern byte.");
}

void test_versioned_capture_round_trips() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const PacketContext context{definition.version, ProtocolState::Play, direction};
            const auto identifier = m1tmc::test::play_packet_identifier(definition.version, direction, "held_item_slot");
            const vector<byte> payload = direction == PacketDirection::ClientToServer ? vector<byte>{byte{0}, byte{5}} : vector<byte>{byte{5}};
            PlayPacketEventSource events;
            auto event = events.make_event({identifier, payload}, context);
            event.session_id = "versioned";
            const auto saved = parse_capture_record(serialize_play_packet_event_json(event));

            require(
                saved &&
                saved->context.protocol_version == definition.version &&
                saved->context.direction == direction &&
                saved->context.state == ProtocolState::Play,
                "Capture serialization and loading must retain every registered protocol context."
            );
            require(
                saved->original &&
                saved->original->identifier == identifier &&
                saved->original->payload == payload,
                "Capture round trips must retain exact packet identities and payload bytes."
            );

            const auto details = m1tmc::describe_capture_record(*saved, 1);

            require(details.contains("Name: held_item_slot") && details.contains("Structure: fully decoded layout"), "Offline inspection must decode against the capture's version and direction.");

            auto opaque = events.make_event({999999, {byte{0xde}, byte{0xad}, byte{0}, byte{0xff}}}, context);
            opaque.session_id = "versioned";
            const auto unknown = parse_capture_record(serialize_play_packet_event_json(opaque));

            require(
                unknown &&
                unknown->original &&
                unknown->original->payload == opaque.original.payload &&
                m1tmc::describe_capture_record(*unknown, 2).contains("unknown layout"),
                "Unknown packets must stay opaque and preserve bytes through every versioned capture round trip."
            );
        }
    }
}

}

int main() {
    test_serializer_round_trip();
    test_payloads_own_data_after_the_source_text_is_replaced();
    test_invalid_records();
    test_stream_recovery();
    test_offline_queries();
    test_byte_search_and_statistics();
    test_result_filters_and_lifecycle();
    test_invalid_search_tables();
    test_versioned_capture_round_trips();
}
