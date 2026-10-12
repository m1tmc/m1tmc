#include "capture/PlayPacketCaptureSerializer.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::Difficulty;
using m1tmc::CapturePayloadMode;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEventSource;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformApplyError;
using m1tmc::PlayPacketTransformResult;
using m1tmc::ProtocolState;
using m1tmc::serialize_play_packet_event_json;
using nlohmann::json;
using std::byte;
using std::runtime_error;
using std::size_t;
using std::move;
using std::vector;
using std::string;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

void test_pass_capture_and_context() {
    PlayPacketEventSource source;
    auto event = source.make_event(MinecraftPacket{0x7FFF, {byte{0}, byte{0x7F}, byte{0x80}, byte{0xFF}}}, SERVERBOUND, {}, false);
    event.dropped_events_before = 2;
    const json record = json::parse(serialize_play_packet_event_json(event));
    require(record["schema_version"] == 3 && record["event"] == "play_packet_processed", "Capture must identify its schema and processing stage.");
    require(record["session_id"] == event.session_id && record["sequence"] == 1, "Capture must identify session and packet order.");
    require(record["timestamp_unix_us"] == event.timestamp_unix_us && record["elapsed_us"] == event.elapsed_us, "Capture must retain both clock values.");
    require(record["dropped_events_before"] == 2, "Capture must expose queue losses.");
    require(record["protocol"] == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 && record["state"] == "play" && record["direction"] == "client_to_server", "Capture must preserve interpretation context.");
    require(record["original"]["id"] == 0x7FFF && record["original"]["name"].is_null(), "Unknown packet must retain its ID without a fabricated name.");
    require(record["original"]["payload_hex"] == "007f80ff" && record["original"]["payload_size"] == 4, "All binary bytes must be preserved in hexadecimal.");
    require(record["original"]["decoded"].is_null() && record["result"] == json{{"ref", "original"}}, "Opaque Pass must reference the original representation.");
    require(record["transform"]["action"] == "pass" && record["transform"]["rules"].empty(), "Pass must have no transformation provenance.");
}

void test_large_payload_and_escaped_metadata() {
    PlayPacketEventSource source;
    vector<byte> payload(256 * 1024);
    string expected_hex;
    constexpr char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < payload.size(); ++i) {
        const auto value = i % 256;
        payload[i] = static_cast<byte>(value);
        expected_hex += digits[value >> 4];
        expected_hex += digits[value & 15];
    }
    auto event = source.make_event(MinecraftPacket{0x7FFF, move(payload)}, CLIENTBOUND, {}, false);
    event.session_id = "session\"\\\n";
    const json record = json::parse(serialize_play_packet_event_json(event));
    require(record["session_id"] == event.session_id, "Metadata must remain JSON escaped.");
    require(record["original"]["payload_hex"] == expected_hex, "Large captures must preserve every byte value.");
    require(record["result"] == json{{"ref", "original"}}, "Large Pass records must not duplicate the original payload.");
    event.transform = PlayPacketTransformResult::modify(MinecraftPacket{0x7FFF, {byte{0xFF}, byte{0}}});
    event.transform->applied_rules.push_back({"rule\"\\\n", PlayPacketTransformAction::Modify});
    const json modified = json::parse(serialize_play_packet_event_json(event));
    require(modified["result"]["payload_hex"] == "ff00", "Opaque modifications must retain replacement bytes.");
    require(modified["transform"]["rules"][0]["rule"] == "rule\"\\\n", "Rule names must remain JSON escaped.");
}

void test_modified_capture() {
    PlayPacketEventSource source;
    const auto event = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{1}}}, CLIENTBOUND, {Difficulty::Hard, 0}, true);
    const json record = json::parse(serialize_play_packet_event_json(event));
    require(record["direction"] == "server_to_client" && record["processing_status"] == "ok", "Successful modification must record its direction and status.");
    require(record["original"]["payload_hex"] == "0101" && record["result"]["payload_hex"] == "0301", "Capture must retain both original and replacement bytes.");
    require(record["original"]["decoded"]["difficulty"] == 1 && record["result"]["decoded"]["difficulty"] == 3, "Both packet representations should expose typed fields.");
    require(record["result"]["decoded"]["locked"] == true, "Unmodified typed fields must remain visible.");
    require(record["transform"]["action"] == "modify" && record["transform"]["rules"][0]["rule"] == "force_difficulty", "Capture must identify the rule and action.");
    const auto slot = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{5}}}, SERVERBOUND, {Difficulty::Hard, 0}, true);
    const json slot_record = json::parse(serialize_play_packet_event_json(slot));
    require(slot_record["original"]["decoded"]["slot"] == 5 && slot_record["result"]["decoded"]["slot"] == 0, "Slot modification must retain original and result fields.");
}

void test_drop_and_error_capture() {
    PlayPacketEventSource source;
    auto event = source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false);
    event.transform = PlayPacketTransformResult::drop();
    event.transform->applied_rules.push_back({"test_drop", PlayPacketTransformAction::Drop});
    const json dropped = json::parse(serialize_play_packet_event_json(event));
    require(dropped["transform"]["action"] == "drop" && dropped["result"].is_null(), "Drop must not invent an outgoing packet.");
    require(dropped["original"]["payload_hex"] == "", "Empty payload must remain representable.");
    const auto malformed = source.make_event(MinecraftPacket{0x0A, {byte{4}}}, CLIENTBOUND, {}, true);
    const json error = json::parse(serialize_play_packet_event_json(malformed));
    require(error["processing_status"] == "decode_error" && error["decode_error"] == "invalid_packet_data", "Decode errors must be descriptive.");
    require(error["original"]["payload_hex"] == "04" && error["result"].is_null() && error["transform"].is_null(), "Failed decoding must retain evidence without claiming forwarding.");
    const auto invalid = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{0}}}, CLIENTBOUND, {static_cast<Difficulty>(4), 0}, true);
    const json failed = json::parse(serialize_play_packet_event_json(invalid));
    require(failed["processing_status"] == "transform_error" && failed["transform_error"] == "packet_encoding_failed" && failed["result"].is_null(), "Transform failures must not expose an outgoing result.");
    auto apply_failed = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{0}}}, CLIENTBOUND, {Difficulty::Hard, 0}, true);
    apply_failed.apply_error = PlayPacketTransformApplyError::PacketCompressionFailed;
    const json application = json::parse(serialize_play_packet_event_json(apply_failed));
    require(application["processing_status"] == "apply_error" && application["apply_error"] == "packet_compression_failed" && application["result"].is_null(), "Application failures must not be labeled successful.");
}

void test_compact_and_metadata_records() {
    PlayPacketEventSource source;
    auto event = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{5}}}, SERVERBOUND, {}, false);
    const json metadata = json::parse(serialize_play_packet_event_json(event, CapturePayloadMode::Metadata));
    require(metadata["payload_mode"] == "metadata" && metadata["original"]["payload_size"] == 2, "Metadata capture must retain packet size and declare its mode.");
    require(!metadata["original"].contains("payload_hex") && !metadata["original"].contains("decoded"), "Metadata capture must omit raw payloads and typed values.");
    event.transform = PlayPacketTransformResult::modify(MinecraftPacket{0x34, {byte{0}, byte{5}}});
    const json identical = json::parse(serialize_play_packet_event_json(event));
    require(identical["transform"]["action"] == "modify" && identical["result"]["ref"] == "original", "Identical modifications must retain their action without duplicating data.");
    event.transform = PlayPacketTransformResult::modify(MinecraftPacket{0x7FFF, {byte{0}, byte{5}}});
    const json id_changed = json::parse(serialize_play_packet_event_json(event));
    require(id_changed["result"]["id"] == 0x7FFF && id_changed["result"]["payload_ref"] == "original.payload_hex" && !id_changed["result"].contains("payload_hex"), "ID-only changes must retain result metadata and reuse the original bytes.");
    event.transform = PlayPacketTransformResult::modify(MinecraftPacket{0x34, {byte{0}, byte{2}}});
    const json changed_metadata = json::parse(serialize_play_packet_event_json(event, CapturePayloadMode::Metadata));
    require(changed_metadata["result"]["payload_size"] == 2 && !changed_metadata["result"].contains("payload_hex") && !changed_metadata["result"].contains("decoded"), "Metadata mode must omit changed payloads too.");
    auto large = source.make_event(MinecraftPacket{0x7FFF, vector<byte>(256 * 1024, byte{0xAB})}, CLIENTBOUND, {}, false);
    const auto full = serialize_play_packet_event_json(large);
    const auto compact = serialize_play_packet_event_json(large, CapturePayloadMode::Metadata);
    require(full.size() < 256 * 1024 * 2 + 2048, "Unchanged full capture must contain only one hex payload.");
    require(compact.size() < 2048, "Metadata capture size must not scale with payload size.");
    event.dropped_events_before = 3;
    const json losses = json::parse(serialize_play_packet_event_json(event, CapturePayloadMode::Full, 5));
    require(losses["dropped_events_before"] == 8, "Losses carried from filtered events must be preserved.");
}

}

int main() {
    test_pass_capture_and_context();
    test_compact_and_metadata_records();
    test_large_payload_and_escaped_metadata();
    test_modified_capture();
    test_drop_and_error_capture();
    PlayPacketEventSource source;
    auto injected = source.make_event(MinecraftPacket{0x0A, {byte{3}, byte{0}}}, CLIENTBOUND, {}, false);
    injected.injected = true;
    injected.replay_of = 42;
    injected.draft_id = 7;
    const json record = json::parse(serialize_play_packet_event_json(injected));
    require(record["event"] == "play_packet_injected" && record["replay_of"] == 42 && record["draft_id"] == 7 && record["original"]["payload_hex"] == "0300" && record["result"]["ref"] == "original", "Injected packets must be distinguishable from received traffic.");
    const auto written = source.make_delivery_event(injected.sequence, CLIENTBOUND, injected.original.identifier, true, "");
    const json written_record = json::parse(serialize_play_packet_event_json(written));
    require(written.sequence > injected.sequence && written.session_id == injected.session_id, "Delivery must have its own event sequence in the same session.");
    require(written_record["event"] == "play_packet_delivery" && written_record["delivery_status"] == "written" && written_record["send_sequence"] == injected.sequence, "Successful writes must correlate with the original queued event.");
    require(!written_record.contains("original") && !written_record.contains("result") && written_record["error"].is_null(), "Delivery metadata must not duplicate packet payloads or claim another packet was sent.");
    const auto failed = source.make_delivery_event(injected.sequence, CLIENTBOUND, injected.original.identifier, false, "Connection closed");
    const json failed_record = json::parse(serialize_play_packet_event_json(failed));
    require(failed_record["delivery_status"] == "failed" && failed_record["error"] == "Connection closed", "Failed writes must record their error.");
    const auto held = source.make_interception_event(SERVERBOUND, 52, 42, "held", 1, 4);
    const json held_record = json::parse(serialize_play_packet_event_json(held));
    require(held_record["event"] == "play_packet_interception" && held_record["held_sequence"] == 42 && held_record["action"] == "held", "Interception must correlate a separate decision event with the held packet.");
    require(held_record["buffered_frames"] == 1 && held_record["buffered_bytes"] == 4 && held_record["packet_id"] == 52 && held_record["direction"] == "client_to_server", "Interception capture must describe its selector and queue.");
    require(!held_record.contains("original") && !held_record.contains("result") && !held_record.contains("delivery_status"), "A hold decision must not claim packet delivery or duplicate payloads.");
    const auto released = source.make_interception_event(SERVERBOUND, 52, 42, "timeout_forward", 3, 24);
    require(released.sequence > held.sequence && released.session_id == held.session_id, "Interception decisions must retain session identity and distinct event sequences.");

    auto edited_forward = source.make_interception_event(SERVERBOUND, 52, 42, "forward_edited", 2, 10);
    edited_forward.interception->replacement = MinecraftPacket{52, {byte{0}, byte{8}}};
    const json edited_full = json::parse(serialize_play_packet_event_json(edited_forward));
    const json edited_metadata = json::parse(serialize_play_packet_event_json(edited_forward, CapturePayloadMode::Metadata));
    require(edited_full["action"] == "forward_edited" && edited_full["replacement"]["payload_hex"] == "0008", "Capture must preserve the explicitly forwarded edited payload.");
    require(edited_metadata["replacement"]["payload_size"] == 2 && !edited_metadata["replacement"].contains("payload_hex"), "Metadata capture must still omit edited bytes.");
    require(!edited_full.contains("delivery_status"), "Forwarding decisions must not claim delivery or Minecraft acceptance.");

    const auto release_written = source.make_delivery_event(edited_forward.sequence, SERVERBOUND, 52, true, "", 42);
    const json release_record = json::parse(serialize_play_packet_event_json(release_written));
    require(release_record["event"] == "play_packet_interception_delivery" && release_record["release_sequence"] == edited_forward.sequence && release_record["held_sequence"] == 42 && release_record["delivery_status"] == "written", "Interception receipt must correlate the write with both the release and held packet.");
    require(!release_record.contains("send_sequence") && !release_record.contains("original") && !release_record.contains("replacement"), "Release receipt must not masquerade as an injection or duplicate payloads.");
    const auto release_failed = source.make_delivery_event(edited_forward.sequence, SERVERBOUND, 52, false, "Operation cancelled", 42);
    const json failed_release_record = json::parse(serialize_play_packet_event_json(release_failed));
    require(failed_release_record["delivery_status"] == "failed" && failed_release_record["error"] == "Operation cancelled", "Failed release receipts must preserve the failure reason.");

}
