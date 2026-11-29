// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "capture/CaptureComparison.hpp"
#include "capture/CaptureReader.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <istream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::apply_capture_option;
using m1tmc::CapturePayloadMode;
using m1tmc::create_play_packet_capture_writer;
using m1tmc::matches_capture_filter;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketCaptureOptions;
using m1tmc::ProtocolState;
using m1tmc::serialize_play_packet_event_json;
using nlohmann::json;

using m1tmc::MinecraftPacket;
using m1tmc::PlayPacketCaptureError;
using m1tmc::PlayPacketCaptureWriter;
using m1tmc::PlayPacketEventSource;
using std::byte;
using std::ifstream;
using std::ofstream;
using std::string;
using std::vector;
using std::filesystem::path;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void test_writer_writes_json_lines() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-play-packet-capture-writer-test.jsonl";
    std::filesystem::remove(capture_path);
    auto writer = create_play_packet_capture_writer(capture_path);

    require(writer.has_value(), "Capture writer should open a writable file.");

    PlayPacketEventSource source;
    const auto first_observation = source.make_event(MinecraftPacket{0x2B, {byte{0x01}}}, CLIENTBOUND);
    const auto second_observation = source.make_event(MinecraftPacket{0x1F, {byte{0x02}, byte{0x03}}}, SERVERBOUND);

    require((*writer)->write(first_observation).has_value(), "First capture record should be written.");
    require((*writer)->write(second_observation).has_value(), "Second capture record should be written.");

    require((*writer)->flush().has_value(), "Capture flush should make buffered records readable.");
    require((*writer)->flush().has_value(), "Repeated capture flush should succeed.");

    ifstream capture_file(capture_path);

    string first_line;
    string second_line;
    string third_line;

    std::getline(capture_file, first_line);
    std::getline(capture_file, second_line);
    std::getline(capture_file, third_line);

    require(!first_line.empty(), "First JSONL record should exist.");
    require(!second_line.empty(), "Second JSONL record should exist.");
    require(third_line.empty(), "Capture should contain exactly two records.");
    require(first_line.find("\"direction\":\"server_to_client\"") != string::npos, "First record should contain its direction.");
    require(second_line.find("\"direction\":\"client_to_server\"") != string::npos, "Second record should contain its direction.");

    capture_file.close();
    writer->reset();
    std::filesystem::remove(capture_path);
}

void test_login_capture_redaction() {
    const path file = std::filesystem::temp_directory_path() / "m1tmc-login-capture-metadata-test.jsonl";
    auto writer = create_play_packet_capture_writer(file);

    require(writer.has_value(), "The Login metadata capture fixture must open.");

    PlayPacketEventSource source;
    auto payload = m1tmc::test::encode_minecraft_string("PrivateFixture");
    payload.resize(payload.size() + 16);
    const auto event = source.make_received_event({0, payload}, {772, ProtocolState::Login, PacketDirection::ClientToServer});
    const auto local = json::parse(serialize_play_packet_event_json(event));

    require(local["original"]["payload_hex"].is_string() && local["original"]["name"] == "login_start", "Explicit local serialization must preserve Login raw inspection and known names.");
    require((*writer)->write(event).has_value() && (*writer)->flush().has_value(), "A full-mode capture must safely write Login metadata.");

    ifstream input(file);
    string line;
    std::getline(input, line);
    const auto saved = json::parse(line);

    require(
        saved["payload_mode"] == "metadata" &&
        saved["original"]["payload_size"] == payload.size() &&
        saved["original"]["name"] == "login_start" &&
        !saved["original"].contains("payload_hex") &&
        !saved["original"].contains("decoded"),
        "Automatic capture must never persist Login payloads even when full capture was configured before Login observation existed."
    );
    require(line.find(local["original"]["payload_hex"].get<string>()) == string::npos && event.original.payload == payload, "Metadata redaction must omit sensitive bytes without mutating the in-memory observation.");

    const auto reopened = m1tmc::parse_capture_record(line);

    require(
        reopened &&
        reopened->original &&
        reopened->original->payload_size == payload.size() &&
        !reopened->original->payload &&
        reopened->result_is_original &&
        !reopened->result &&
        !reopened->replacement,
        "Reopening a Login capture must not recover redacted bytes through either the original packet or its result alias."
    );

    for (const auto variant : {m1tmc::CapturePayloadSelection::Original, m1tmc::CapturePayloadSelection::Result}) {
        const auto snapshot = m1tmc::snapshot_capture_packet(*reopened, variant, file.string(), 1);

        require(
            snapshot &&
            snapshot->packet.payload_size == payload.size() &&
            !snapshot->packet.payload,
            "Original and result packet exports must both retain metadata-only Login redaction."
        );
    }

    input.close();
    writer->reset();
    std::filesystem::remove(file);
}

void test_writer_reports_stream_failures() {
    PlayPacketCaptureWriter writer(ofstream{});
    PlayPacketEventSource source;
    const auto event = source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND);
    const auto written = writer.write(event);

    require(!written && written.error() == PlayPacketCaptureError::WriteFailed, "Failed writes must be reported.");
    require(writer.status().state == m1tmc::CaptureState::Failed, "Capture status must retain stream failures.");

    const auto flushed = writer.flush();

    require(!flushed && flushed.error() == PlayPacketCaptureError::WriteFailed, "Failed flushes must be reported.");
}

void test_writer_rejects_unopenable_path() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-nonexistent-directory" / "capture.jsonl";
    std::filesystem::remove_all(capture_path.parent_path());
    const auto writer = create_play_packet_capture_writer(capture_path);

    require(!writer.has_value(), "Capture writer should reject an unopenable path.");
    require(writer.error() == PlayPacketCaptureError::OpenFailed, "Unopenable path should report OpenFailed.");
}

void test_capture_options() {
    PlayPacketCaptureOptions options;

    require(options.maximum_bytes == 64 * 1024 * 1024, "Capture must have a bounded default size.");
    require(apply_capture_option(options, "--capture-packets", "0x34,10,0X34").has_value() && options.packet_ids.size() == 2, "Packet filters must parse decimal and hexadecimal IDs and remove duplicates.");
    require(apply_capture_option(options, "--capture-direction", "c2s").has_value(), "Clientbound/serverbound filters must parse.");
    require(apply_capture_option(options, "--capture-payload", "metadata").has_value() && options.payload_mode == CapturePayloadMode::Metadata, "Metadata option must parse.");
    require(apply_capture_option(options, "--capture-max-bytes", "0").has_value() && options.maximum_bytes == 0, "Zero must explicitly disable the file limit.");

    for (const auto* invalid : {"", "0x", "1,", ",1", "1,,2", "-1", "0x80000000", "2147483648", "1,gg"}) {
        require(!apply_capture_option(options, "--capture-packets", invalid) && options.packet_ids.size() == 2, "Invalid packet lists must be rejected without partial configuration changes.");
    }

    for (const auto* invalid : {"", "-1", "+1", "1MB", "18446744073709551616"}) {
        require(!apply_capture_option(options, "--capture-max-bytes", invalid), "Invalid byte limits must be rejected.");
    }

    require(!apply_capture_option(options, "--capture-direction", "up") && !apply_capture_option(options, "--capture-payload", "hex"), "Invalid capture modes must be rejected.");
    require(!apply_capture_option(options, "--capture-typo", "1"), "Unknown capture options must be rejected.");

    PlayPacketEventSource source;
    const auto selected = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{2}}}, SERVERBOUND);
    const auto opposite = source.make_event(MinecraftPacket{0x34, {}}, CLIENTBOUND);

    require(matches_capture_filter(selected, options) && !matches_capture_filter(opposite, options), "Direction and ID filters must combine with AND semantics.");

    const auto delivery = source.make_delivery_event(selected.sequence, SERVERBOUND, 0x34, true, "");

    require(matches_capture_filter(delivery, options), "Delivery events must follow the same filter as their injection.");
    require(apply_capture_option(options, "--capture-packets", "all").has_value(), "All packet IDs should be accepted.");
    require(apply_capture_option(options, "--capture-direction", "both").has_value(), "Both directions should be accepted.");
    require(matches_capture_filter(opposite, options), "All/both must remove prior filtering.");
}

void test_filtering_and_metadata_output() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-filtered-capture-test.jsonl";
    PlayPacketCaptureOptions options;
    options.direction = PacketDirection::ClientToServer;
    options.packet_ids = {0x34};
    options.payload_mode = CapturePayloadMode::Metadata;
    auto writer = create_play_packet_capture_writer(capture_path, options);

    require(writer.has_value(), "Filtered capture should open.");

    PlayPacketEventSource source;
    auto excluded = source.make_event(MinecraftPacket{0x34, {}}, CLIENTBOUND);
    excluded.dropped_events_before = 5;

    require((*writer)->write(excluded).has_value(), "Excluded events must not be write errors.");

    const auto wrong_id = source.make_event(MinecraftPacket{0x7FFF, {}}, SERVERBOUND);

    require((*writer)->write(wrong_id).has_value(), "Nonmatching IDs should be skipped.");

    auto selected = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{5}}}, SERVERBOUND);
    selected.injected = true;
    selected.dropped_events_before = 2;

    require((*writer)->write(selected).has_value(), "Matching injection should be captured.");

    const auto completion = source.make_delivery_event(selected.sequence, SERVERBOUND, 0x34, true, "");

    require((*writer)->write(completion).has_value() && (*writer)->flush().has_value(), "Matching completion should be captured.");

    const auto status = (*writer)->status();

    require(
        status.state == m1tmc::CaptureState::Active &&
        status.records == 2 &&
        status.filtered == 2 &&
        status.bytes > 0,
        "Capture status must report active records, filtered events and accepted bytes."
    );

    ifstream input(capture_path);
    string line;
    std::getline(input, line);
    const json packet = json::parse(line);

    require(packet["sequence"] == selected.sequence && packet["dropped_events_before"] == 7, "Filtering must retain selected sequence and preserve queue loss markers.");
    require(packet["payload_mode"] == "metadata" && !packet["original"].contains("payload_hex"), "Writer must apply metadata mode.");

    std::getline(input, line);
    const json delivered = json::parse(line);

    require(
        delivered["event"] == "play_packet_delivery" &&
        delivered["send_sequence"] == selected.sequence &&
        delivered["dropped_events_before"] == 0,
        "Completion must correlate and not repeat prior loss markers."
    );
    require(!std::getline(input, line), "Only the selected injection and completion should be written.");

    input.close();
    writer->reset();
    std::filesystem::remove(capture_path);
}

void test_file_limit() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-limited-capture-test.jsonl";
    PlayPacketEventSource source;
    const auto event = source.make_event(MinecraftPacket{0x7FFF, {byte{1}}}, CLIENTBOUND);
    const auto record = serialize_play_packet_event_json(event);
    PlayPacketCaptureOptions options;
    options.maximum_bytes = record.size() + 1;
    auto writer = create_play_packet_capture_writer(capture_path, options);

    require(writer && (*writer)->write(event), "A record exactly filling the limit, including newline, must fit.");

    const auto stopped = (*writer)->write(event);

    require(!stopped && stopped.error() == PlayPacketCaptureError::SizeLimitReached, "Next record must stop capture before exceeding the budget.");
    require(std::filesystem::file_size(capture_path) == options.maximum_bytes, "Size-limit stop must flush the complete prefix without exceeding the limit.");
    require(
        (*writer)->status().state == m1tmc::CaptureState::LimitReached &&
        (*writer)->status().records == 1 &&
        (*writer)->status().bytes == options.maximum_bytes,
        "Capture status must preserve its stopped state and exact completed prefix."
    );
    require(!(*writer)->write(event), "A stopped capture must not resume writing smaller records.");

    ifstream input(capture_path);
    string line;
    std::getline(input, line);

    require(line == record && !std::getline(input, line), "Limit must preserve valid JSONL without a partial final record.");

    input.close();
    writer->reset();
    options.maximum_bytes = record.size();
    writer = create_play_packet_capture_writer(capture_path, options);

    require(
        writer &&
        !(*writer)->write(event) &&
        std::filesystem::file_size(capture_path) == 0,
        "An oversized first record must leave an empty file."
    );

    writer->reset();
    options.maximum_bytes = 0;
    writer = create_play_packet_capture_writer(capture_path, options);

    require(
        writer &&
        (*writer)->write(event) &&
        (*writer)->write(event) &&
        (*writer)->flush(),
        "Explicit unlimited mode must allow multiple records."
    );
    require(std::filesystem::file_size(capture_path) == 2 * (record.size() + 1), "Unlimited mode must preserve complete records.");

    writer->reset();
    std::filesystem::remove(capture_path);
}

void test_concurrent_file_limit() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-concurrent-capture-test.jsonl";
    PlayPacketEventSource source;
    const auto event = source.make_event({0x7fff, {byte{1}, byte{2}}}, CLIENTBOUND);
    const string record = serialize_play_packet_event_json(event);
    PlayPacketCaptureOptions options;
    options.maximum_bytes = 17 * (record.size() + 1);
    auto opened = create_play_packet_capture_writer(capture_path, options);

    require(opened.has_value(), "Concurrent capture fixture must open.");

    std::atomic<unsigned int> accepted{0};
    std::atomic<unsigned int> limited{0};
    std::atomic<unsigned int> failed{0};
    vector<std::thread> threads;

    for (unsigned int index = 0; index < 4; ++index) {
        threads.emplace_back([writer = *opened, &event, &accepted, &limited, &failed] {
            for (unsigned int attempt = 0; attempt < 16; ++attempt) {
                const auto result = writer->write(event);

                if (result) {
                    ++accepted;
                } else if (result.error() == PlayPacketCaptureError::SizeLimitReached) {
                    ++limited;
                } else {
                    ++failed;
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    require(
        accepted == 17 &&
        limited == 47 &&
        failed == 0,
        "Concurrent writes must consume the file budget exactly once per complete record."
    );
    require((*opened)->flush().has_value(), "The completed prefix must remain flushable after the limit.");

    const auto status = (*opened)->status();

    require(
        status.state == m1tmc::CaptureState::LimitReached &&
        status.records == 17 &&
        status.bytes == options.maximum_bytes,
        "Published status must retain the exact accepted prefix."
    );

    ifstream input(capture_path);
    string line;
    unsigned int lines = 0;

    while (std::getline(input, line)) {
        require(line == record, "Concurrent writes must not interleave or truncate JSONL records.");

        ++lines;
    }

    require(lines == 17 && std::filesystem::file_size(capture_path) == options.maximum_bytes, "Concurrent capture must stay within its file limit.");

    input.close();
    opened->reset();
    std::filesystem::remove(capture_path);
}

}

int main() {
    test_writer_writes_json_lines();
    test_login_capture_redaction();
    test_capture_options();
    test_filtering_and_metadata_output();
    test_file_limit();
    test_concurrent_file_limit();
    test_writer_rejects_unopenable_path();
    test_writer_reports_stream_failures();

    return 0;
}
