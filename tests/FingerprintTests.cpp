#include "research/FingerprintCollector.hpp"
#include "control/ConsoleCommand.hpp"
#include "control/FingerprintInspection.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"
#include "crypto/AesCfb8Cipher.hpp"
#include "protocol/status/StatusProtocolConstants.hpp"
#include "protocol/versions/v772/ConfigurationPacketDefinitions.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

using m1tmc::AesCfb8Cipher;
using m1tmc::ConsoleAction;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintEvidence;
using m1tmc::FingerprintLimits;
using m1tmc::FingerprintSignal;
using m1tmc::FingerprintSnapshot;
using m1tmc::FingerprintSource;
using m1tmc::MinecraftFrameDecoder;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketInterception;
using m1tmc::PlayPacketTransformResult;
using m1tmc::ProtocolState;
using m1tmc::decode_compressed_packet;
using m1tmc::encode_compressed_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_varint;
using m1tmc::parse_console_command;
using m1tmc::v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
using m1tmc::v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
using std::byte;
using std::cerr;
using std::cout;
using std::exception;
using std::int32_t;
using std::move;
using std::runtime_error;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

void require(bool condition, string_view message) {
    if (!condition) throw runtime_error(string(message));
}

vector<byte> bytes(string_view text) {
    vector<byte> result;
    for (const unsigned char character : text) result.push_back(static_cast<byte>(character));
    return result;
}

vector<byte> text(string_view value) {
    auto result = encode_varint(static_cast<int32_t>(value.size()));
    const auto data = bytes(value);
    result.insert(result.end(), data.begin(), data.end());
    return result;
}

vector<byte> custom(string_view channel, const vector<byte>& data = {}) {
    auto result = text(channel);
    result.insert(result.end(), data.begin(), data.end());
    return result;
}

FingerprintSource source(ProtocolState state, uint64_t session = 1, uint64_t sequence = 1) {
    FingerprintSource result;
    result.session = session;
    result.context = {772, state, PacketDirection::ServerToClient};
    result.packet_id = state == ProtocolState::Status ? m1tmc::STATUS_INFORMATION_PACKET_IDENTIFIER : state == ProtocolState::Configuration ? CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER : CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    if (state == ProtocolState::Play) result.play_sequence = sequence;
    result.timestamp_unix_us = static_cast<std::int64_t>(sequence * 100);
    return result;
}

PlayPacketEvent event(const vector<byte>& payload, uint64_t sequence = 1) {
    PlayPacketEvent result;
    result.sequence = sequence;
    result.timestamp_unix_us = static_cast<std::int64_t>(sequence * 100);
    result.original.context = {772, ProtocolState::Play, PacketDirection::ServerToClient};
    result.original.identifier = CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    result.original.payload = payload;
    return result;
}

FingerprintEvidence entry(const FingerprintSnapshot& snapshot, FingerprintSignal signal, string_view value) {
    const auto found = std::ranges::find_if(snapshot.entries, [&](const auto& item) { return item.signal == signal && item.value == value; });
    require(found != snapshot.entries.end(), "Expected evidence must be retained.");
    return *found;
}

bool contains(const FingerprintSnapshot& snapshot, FingerprintSignal signal) {
    return std::ranges::any_of(snapshot.entries, [&](const auto& item) { return item.signal == signal; });
}

void test_status_claims() {
    FingerprintCollector collector;
    const auto payload = text(R"({"version":{"name":"Paper 1.21.8","protocol":773},"enforcesSecureChat":true,"favicon":"ignored","plugins":["unverified"]})");
    collector.record(payload, source(ProtocolState::Status, 1));
    auto snapshot = collector.snapshot(1);
    require(snapshot.entries.size() == 3, "Status must extract only the supported advertised fields.");
    const auto version = entry(snapshot, FingerprintSignal::StatusVersion, "Paper 1.21.8");
    require(version.first.session == 1 && version.first.context.protocol_version == 772 && !version.first.play_sequence, "Status provenance must retain the handshake version without inventing a Play sequence.");
    require(version.sample.identifier == 0 && version.sample.payload == payload, "Status evidence must own the original payload.");
    entry(snapshot, FingerprintSignal::StatusProtocol, "773");
    entry(snapshot, FingerprintSignal::SecureChat, "true");
    collector.record(text(R"({"version":{"name":"Other server","protocol":772},"enforcesSecureChat":false})"), source(ProtocolState::Status, 2));
    require(collector.snapshot(1).entries.size() == 3 && collector.snapshot(2).entries.size() == 3 && collector.snapshot().entries.size() == 6, "Separate connections must retain their own claims after the earlier caller disappears.");
    snapshot.entries.front().sample.payload.clear();
    require(collector.snapshot(1).entries.front().sample.payload == payload, "Snapshots must not expose mutable collector storage.");
}

void test_brands_and_channels() {
    FingerprintCollector collector;
    const auto brand = custom("minecraft:brand", text("Paper"));
    collector.record(brand, source(ProtocolState::Configuration, 2));
    collector.record_play(event(brand, 900), 2);
    collector.record_play(event(custom("example:opaque", {byte{255}, byte{0}}), 901), 2);
    const string registrations("example:one\0example:two\0example:one\0", 36);
    collector.record(custom("minecraft:register", bytes(registrations)), source(ProtocolState::Configuration, 2, 3));
    const auto snapshot = collector.snapshot(2);
    require(snapshot.entries.size() == 8, "Configuration, Play, opaque channels and registrations must produce separate evidence.");
    entry(snapshot, FingerprintSignal::RegisteredChannel, "example:one");
    entry(snapshot, FingerprintSignal::RegisteredChannel, "example:two");
    const auto play = std::ranges::find_if(snapshot.entries, [](const auto& item) { return item.signal == FingerprintSignal::ServerBrand && item.first.context.state == ProtocolState::Play; });
    require(play != snapshot.entries.end() && play->first.play_sequence == 900 && play->sample.payload == brand, "Play evidence must retain the original packet sequence and bytes.");
    require(snapshot.stats.relevant_packets == 4 && snapshot.stats.malformed_packets == 0, "Each original relevant packet must be counted once.");
}

void test_originals_and_exclusions() {
    FingerprintCollector collector;
    auto received = event(custom("minecraft:brand", text("Original server")), 70);
    received.transform = PlayPacketTransformResult::modify({CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER, custom("minecraft:brand", text("Edited server"))});
    collector.record_play(received, 3);
    received.injected = true;
    collector.record_play(received, 3);
    received.injected = false;
    received.delivery = PlayPacketDelivery{70, true, ""};
    collector.record_play(received, 3);
    received.delivery.reset();
    received.interception = PlayPacketInterception{70, "held", 1, 20};
    collector.record_play(received, 3);
    received.interception.reset();
    received.original.context.direction = PacketDirection::ClientToServer;
    collector.record_play(received, 3);
    received.original.context.direction = PacketDirection::ServerToClient;
    received.original.context.protocol_version = 773;
    collector.record_play(received, 3);
    received.original.context.protocol_version = 772;
    received.original.identifier = CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER + 1;
    collector.record_play(received, 3);
    collector.record_play(event(custom("example:channel")), 0);
    auto client = source(ProtocolState::Configuration);
    client.context.direction = PacketDirection::ClientToServer;
    collector.record(custom("minecraft:brand", text("Client brand")), client);
    const auto snapshot = collector.snapshot();
    require(snapshot.entries.size() == 2 && snapshot.stats.relevant_packets == 1, "Injected, client, bookkeeping, unsupported-version and unrelated packets must be excluded.");
    entry(snapshot, FingerprintSignal::ServerBrand, "Original server");
}

void test_repetition_and_provenance() {
    FingerprintCollector collector;
    const auto first = custom("example:opaque", {byte{1}});
    collector.record(first, source(ProtocolState::Play, 2, 10));
    collector.record(custom("example:opaque", {byte{2}}), source(ProtocolState::Play, 2, 11));
    auto snapshot = collector.snapshot(2);
    require(snapshot.entries.size() == 1, "Repeated channel observations must coalesce within a session and state.");
    const auto retained = snapshot.entries.front();
    require(retained.observations == 2 && retained.first.play_sequence == 10 && retained.last.play_sequence == 11 && retained.sample.payload == first, "Coalescing must preserve first evidence bytes and both source timestamps.");
    collector.record(first, source(ProtocolState::Configuration, 2, 12));
    collector.record(first, source(ProtocolState::Play, 4, 13));
    require(collector.snapshot(2).entries.size() == 2 && collector.snapshot(4).entries.size() == 1, "Evidence must not merge different states or session numbers.");
}

void test_malformed_status() {
    FingerprintCollector collector;
    for (const string_view invalid : {"{", "[]", "null", R"({"version":{"name":"bad)"}) collector.record(text(invalid), source(ProtocolState::Status));
    auto trailing = text(R"({"version":{"name":"must not appear"}})");
    trailing.push_back(byte{0});
    collector.record(trailing, source(ProtocolState::Status));
    collector.record(vector<byte>{byte{255}, byte{255}, byte{255}, byte{255}, byte{127}}, source(ProtocolState::Status));
    require(collector.snapshot().entries.empty() && collector.snapshot().stats.malformed_packets == 6, "Malformed JSON and string envelopes must not create status claims.");
    collector.record(text(R"({"version":{"name":17,"protocol":18446744073709551615},"enforcesSecureChat":"true"})"), source(ProtocolState::Status));
    require(collector.snapshot().entries.empty(), "Incorrect JSON types and out-of-range protocols must not become evidence.");
    collector.record(text(R"({"version":{"protocol":772.0}})"), source(ProtocolState::Status));
    require(collector.snapshot().entries.empty(), "Floating point protocol claims must not be silently coerced.");
}

void test_json_depth_and_escapes() {
    FingerprintLimits limits;
    limits.json_depth = 2;
    FingerprintCollector collector(limits);
    collector.record(text(R"({"version":{"name":"Paper [{\"quoted\"}]"}})"), source(ProtocolState::Status));
    require(collector.snapshot().entries.size() == 1, "Braces and escapes inside JSON strings must not count as nesting.");
    collector.record(text(R"({"version":{"name":"hidden","extra":[[[0]]]}})"), source(ProtocolState::Status));
    require(collector.snapshot().entries.size() == 1 && collector.snapshot().stats.skipped_packets == 1, "Depth limits must reject the entire over-budget status document before DOM parsing.");
    string deep(10000, '[');
    deep += string(10000, ']');
    collector.record(text(deep), source(ProtocolState::Status));
    require(collector.snapshot().stats.skipped_packets == 2, "Deep hostile documents must stop at the depth guard.");
}

void test_malformed_custom_payload() {
    FingerprintCollector collector;
    collector.record(custom("Invalid:channel"), source(ProtocolState::Configuration));
    collector.record(custom("example:bad:channel"), source(ProtocolState::Configuration));
    collector.record(vector<byte>{byte{255}}, source(ProtocolState::Configuration));
    auto trailing = custom("minecraft:brand", text("not valid"));
    trailing.push_back(byte{0});
    collector.record(trailing, source(ProtocolState::Configuration));
    collector.record(custom("minecraft:brand", {byte{2}, byte{255}, byte{255}}), source(ProtocolState::Configuration));
    collector.record(custom("minecraft:register", bytes(string("example:ok\0\0example:other", 25))), source(ProtocolState::Configuration));
    collector.record(custom("minecraft:register", bytes(string("example:ok\0Invalid:channel", 26))), source(ProtocolState::Configuration));
    const auto snapshot = collector.snapshot();
    require(snapshot.stats.malformed_packets == 7, "Malformed channel envelopes, brands and registration lists must be counted.");
    require(!contains(snapshot, FingerprintSignal::ServerBrand) && !contains(snapshot, FingerprintSignal::RegisteredChannel), "Invalid inner data must not create partial brand or registration claims.");
    require(snapshot.entries.size() == 2, "A valid outer channel remains evidence even when its inner data is malformed.");
}

void test_limits_and_owned_samples() {
    FingerprintLimits limits;
    limits.evidence = 2;
    FingerprintCollector collector(limits);
    collector.record(custom("a:one"), source(ProtocolState::Play, 1, 1));
    collector.record(custom("a:two"), source(ProtocolState::Play, 1, 2));
    collector.record(custom("a:three"), source(ProtocolState::Play, 1, 3));
    auto snapshot = collector.snapshot();
    require(snapshot.entries.size() == 2 && snapshot.stats.evicted_evidence == 1 && snapshot.entries.front().id == 2, "Row limits must evict oldest evidence with stable monotonic IDs.");
    limits.evidence = 100;
    limits.payload_bytes = 18;
    collector = FingerprintCollector(limits);
    collector.record(custom("a:one", {byte{0}, byte{1}}), source(ProtocolState::Play));
    collector.record(custom("a:two", {byte{0}, byte{1}}), source(ProtocolState::Play));
    collector.record(custom("a:three", {byte{0}, byte{1}}), source(ProtocolState::Play));
    snapshot = collector.snapshot();
    size_t total = 0;
    for (const auto& item : snapshot.entries) total += item.sample.payload.size();
    require(total == snapshot.stats.payload_bytes && total <= limits.payload_bytes && snapshot.stats.evicted_evidence == 1, "Owned packet samples must obey the total payload byte budget.");
    collector.record(custom("a:large", vector<byte>(20)), source(ProtocolState::Play));
    require(collector.snapshot().entries.size() == snapshot.entries.size() && collector.snapshot().stats.skipped_packets == 1, "An oversized packet must not evict previously retained evidence.");
    limits.packet_bytes = 4;
    collector = FingerprintCollector(limits);
    collector.record(custom("a:one"), source(ProtocolState::Play));
    require(collector.snapshot().entries.empty() && collector.snapshot().stats.skipped_packets == 1, "Per-packet limits must stop decoding and retention.");
    limits.packet_bytes = 100;
    limits.evidence = 0;
    collector = FingerprintCollector(limits);
    collector.record(custom("a:one"), source(ProtocolState::Play));
    require(collector.snapshot().entries.empty() && collector.snapshot().stats.rejected_signals == 1, "Zero evidence capacity must reject new rows safely.");
}

void test_channel_and_value_limits() {
    FingerprintLimits limits;
    limits.registered_channels = 1;
    limits.value_bytes = 32;
    FingerprintCollector collector(limits);
    collector.record(custom("minecraft:register", bytes(string("example:one\0example:two", 23))), source(ProtocolState::Configuration));
    require(!contains(collector.snapshot(), FingerprintSignal::RegisteredChannel) && collector.snapshot().stats.skipped_packets == 1, "Registration limits must reject the entire list, keeping only the outer channel.");
    collector.record(text(R"({"version":{"name":"012345678901234567890123456789012"}})"), source(ProtocolState::Status));
    require(!contains(collector.snapshot(), FingerprintSignal::StatusVersion) && collector.snapshot().stats.rejected_signals == 1, "Long claims must not be truncated into misleading values.");
}

void test_frames_compression_and_encryption() {
    FingerprintCollector collector;
    const auto original = custom("minecraft:brand", text("Paper"));
    auto packet = encode_varint(CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER);
    packet.insert(packet.end(), original.begin(), original.end());
    for (const int32_t threshold : {1, 256}) {
        const auto compressed = encode_compressed_packet(packet, threshold);
        require(compressed.has_value(), "Compressed fixture must encode.");
        const auto framed = encode_minecraft_frame(*compressed);
        require(framed.has_value(), "Compressed fixture must frame.");
        MinecraftSharedSecret secret{};
        auto encryptor = AesCfb8Cipher::create_encryptor(secret), decryptor = AesCfb8Cipher::create_decryptor(secret);
        require(encryptor.has_value() && decryptor.has_value(), "Encrypted fixture must initialize.");
        const auto encrypted = encryptor->process(*framed);
        require(encrypted.has_value(), "Encrypted fixture must encode.");
        MinecraftFrameDecoder decoder;
        size_t frames = 0;
        for (const auto character : *encrypted) {
            const vector<byte> part{character};
            const auto plain = decryptor->process(part);
            require(plain.has_value(), "Fragmented encryption must decode.");
            decoder.append(*plain);
            const auto decoded = decoder.next_frame();
            require(decoded.has_value(), "Fragmented framing must decode.");
            if (!decoded->has_value()) continue;
            const auto payload = decode_compressed_packet((**decoded).packet_data, threshold);
            require(payload.has_value() && *payload == packet, "Evidence inspection must receive exactly the decrypted, decompressed packet.");
            collector.record_frame(*payload, source(ProtocolState::Configuration, static_cast<uint64_t>(threshold)));
            require(*payload == packet, "Passive collection must preserve all original bytes.");
            ++frames;
        }
        require(frames == 1, "A fragmented encrypted stream must yield exactly one evidence packet.");
    }
    const auto snapshot = collector.snapshot();
    require(snapshot.entries.size() == 4 && snapshot.stats.relevant_packets == 2, "Both compressed and uncompressed packet bodies must collect Configuration evidence.");
    collector.record_frame(vector<byte>{byte{128}}, source(ProtocolState::Configuration));
    require(collector.snapshot().stats.malformed_packets == 1, "Incomplete IDs must not enter the collector.");
}

void test_commands_and_output() {
    const auto all = parse_console_command("fingerprint"), selected = parse_console_command("fingerprint 2");
    require(all && all->action == ConsoleAction::Fingerprint && !all->session, "Fingerprint command must support all retained sessions.");
    require(selected && selected->action == ConsoleAction::Fingerprint && selected->session == 2, "Fingerprint command must select a session even after closure.");
    for (const string_view invalid : {"fingerprint 0", "fingerprint -1", "fingerprint two", "fingerprint 2 extra", "fingerprint 18446744073709551616"}) require(!parse_console_command(invalid), "Invalid fingerprint command arguments must be rejected.");
    FingerprintCollector collector;
    collector.record(custom("minecraft:brand", text("Paper\n\033[31m")), source(ProtocolState::Configuration));
    const auto output = m1tmc::describe_fingerprint(collector.snapshot());
    require(output.find("Paper\\n\\u001b[31m") != string::npos && output.find('\033') == string::npos, "Server strings must be escaped for terminal display.");
    require(output.find("not verified plugin") != string::npos && output.find("state=configuration s2c protocol=772 id=0x1") != string::npos, "Output must expose evidence provenance without claiming confirmed plugins.");
    require(m1tmc::describe_fingerprint({}).find("disabled") != string::npos, "Disabled collection must be distinguishable from no evidence.");
}

}

int main() {
    try {
        test_status_claims();
        test_brands_and_channels();
        test_originals_and_exclusions();
        test_repetition_and_provenance();
        test_malformed_status();
        test_json_depth_and_escapes();
        test_malformed_custom_payload();
        test_limits_and_owned_samples();
        test_channel_and_value_limits();
        test_frames_compression_and_encryption();
        test_commands_and_output();
        cout << "Fingerprint tests passed.\n";
        return 0;
    } catch (const exception& error) {
        cerr << error.what() << '\n';
        return 1;
    }
}
