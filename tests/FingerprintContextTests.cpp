#include "research/FingerprintContext.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/FingerprintComparison.hpp"
#include "control/FingerprintInspection.hpp"
#include "codec/VarInt.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::CompletionTarget;
using m1tmc::FingerprintChangeKind;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintConfidence;
using m1tmc::FingerprintEvidence;
using m1tmc::FingerprintLimits;
using m1tmc::FingerprintReport;
using m1tmc::FingerprintSignal;
using m1tmc::FingerprintSource;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketInterception;
using m1tmc::PlayPacketTransformResult;
using m1tmc::ProtocolState;
using m1tmc::analyze_fingerprint;
using m1tmc::completion_context;
using m1tmc::compare_fingerprint_archives;
using m1tmc::decode_fingerprint_archive;
using m1tmc::describe_fingerprint_packet;
using m1tmc::encode_fingerprint_archive;
using m1tmc::encode_varint;
using m1tmc::make_fingerprint_archive;
using m1tmc::v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
using m1tmc::v772::CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER;
using m1tmc::v772::CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER;
using m1tmc::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
using m1tmc::v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
using nlohmann::json;
using std::byte;
using std::int32_t;
using std::int64_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

void require(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

void append_varint(vector<byte>& payload, int32_t value) {
    const auto bytes = encode_varint(value);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

void append_bytes(vector<byte>& payload, string_view value) {
    for (const unsigned char character : value) {
        payload.push_back(static_cast<byte>(character));
    }
}

void encode_string(vector<byte>& payload, string_view value) {
    append_varint(payload, static_cast<int32_t>(value.size()));
    append_bytes(payload, value);
}

void append_nbt_string(vector<byte>& payload, string_view value) {
    payload.push_back(static_cast<byte>(value.size() >> 8));
    payload.push_back(static_cast<byte>(value.size()));
    append_bytes(payload, value);
}

MinecraftPacket request(string_view input, int32_t transaction = 7) {
    MinecraftPacket packet{SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, transaction);
    encode_string(packet.payload, input);
    return packet;
}

MinecraftPacket response(string_view value, int32_t transaction = 7, int32_t start = 1, int32_t length = 2) {
    MinecraftPacket packet{CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, transaction);
    append_varint(packet.payload, start);
    append_varint(packet.payload, length);
    append_varint(packet.payload, 1);
    encode_string(packet.payload, value);
    packet.payload.push_back(byte{0});
    return packet;
}

FingerprintSource source(const MinecraftPacket& packet, uint64_t sequence, uint64_t session = 1, int64_t timestamp = 0) {
    const auto direction = packet.identifier == SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
    return {session, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, direction}, packet.identifier, sequence, timestamp ? timestamp : static_cast<int64_t>(sequence * 1000)};
}

void record(FingerprintCollector& collector, const MinecraftPacket& packet, uint64_t sequence, uint64_t session = 1, int64_t timestamp = 0) {
    collector.record(packet.payload, source(packet, sequence, session, timestamp));
}

const m1tmc::FingerprintFinding* find(const FingerprintReport& report, string_view key, string_view value) {
    const auto row = std::ranges::find_if(report.findings, [&](const auto& item) { return item.key == key && item.value == value; });
    return row == report.findings.end() ? nullptr : &*row;
}

void test_pairing_and_classification() {
    FingerprintCollector collector;
    const auto query = request("/vu");
    const auto answer = response("vulcan");
    record(collector, query, 1);
    require(collector.snapshot().entries.empty(), "Client input alone must not become server evidence or a plugin candidate.");
    record(collector, answer, 2);
    auto snapshot = collector.snapshot();
    require(snapshot.entries.size() == 1 && snapshot.entries[0].request && snapshot.stats.payload_bytes == query.payload.size() + answer.payload.size(), "Both original samples must be owned and counted in the retained byte budget.");
    const auto row = snapshot.entries[0];
    require(row.request->sample.payload == query.payload && row.sample.payload == answer.payload && row.request->source.play_sequence == 1 && row.first.play_sequence == 2, "Request and server response must retain distinct sequence and direction provenance.");
    const auto context = completion_context(row);
    require(context && context->input == "/vu" && context->target == CompletionTarget::Root, "A transaction-matched root range must retain the exact input.");
    auto report = analyze_fingerprint(snapshot);
    require(find(report, "command.completion.root", "vulcan") && find(report, "anticheat.candidate", "Vulcan") && find(report, "anticheat.candidate", "Vulcan")->confidence == FingerprintConfidence::Low, "A root suggestion may support only a low-confidence catalog candidate.");
    record(collector, request("/vu", 8), 3);
    record(collector, response("vulcan", 8), 4);
    snapshot = collector.snapshot();
    require(snapshot.entries.size() == 1 && snapshot.entries[0].observations == 2 && snapshot.entries[0].request->source.play_sequence == 1 && snapshot.entries[0].last.play_sequence == 4, "Equivalent input and ranges must deduplicate while retaining the first matched pair.");
    require(find(analyze_fingerprint(snapshot), "anticheat.candidate", "Vulcan")->confidence == FingerprintConfidence::Low, "Repeated replies must not raise confidence.");
    record(collector, request("/msg vu", 9), 5);
    record(collector, response("vulcan", 9, 5, 2), 6);
    report = analyze_fingerprint(collector.snapshot());
    require(collector.snapshot().entries.size() == 2 && find(report, "command.completion.argument", "vulcan"), "Identical text in an argument must keep a separate input context.");
    const auto candidate = find(report, "anticheat.candidate", "Vulcan");
    require(candidate && candidate->evidence_ids == vector<uint64_t>{1}, "Argument or player-name suggestions must not support anti-cheat inference.");
    FingerprintCollector namespaced;
    record(namespaced, request("/luckperms:lu"), 1);
    record(namespaced, response("luckperms", 7, 11, 2), 2);
    report = analyze_fingerprint(namespaced.snapshot());
    require(find(report, "command.completion.root", "luckperms:luckperms") && find(report, "plugin.candidate", "LuckPerms")->confidence == FingerprintConfidence::Low, "Partial replacement ranges must reconstruct the root before namespace matching.");
    FingerprintCollector typed;
    record(typed, request("/vulcan player "), 1);
    record(typed, response("Alice", 7, 15, 0), 2);
    require(!find(analyze_fingerprint(typed.snapshot()), "anticheat.candidate", "Vulcan"), "A plugin name typed by the client must never become server identity evidence.");
    FingerprintCollector client_namespace;
    record(client_namespace, request("/vulcan:te"), 1);
    record(client_namespace, response("test", 7, 8, 2), 2);
    const auto client_report = analyze_fingerprint(client_namespace.snapshot());
    require(find(client_report, "command.completion.root", "vulcan:test") && !find(client_report, "anticheat.candidate", "Vulcan"), "A namespace appearing only in typed input must not identify a plugin even when the server completes its suffix.");
    const auto description = describe_fingerprint_packet(row);
    require(description.contains("Input: \"/vu\"") && description.contains("c2s protocol=772") && description.contains("replacement target: root"), "Inspection must show request provenance separately from the server sample.");
}

void test_sessions_order_and_ambiguity() {
    FingerprintCollector collector;
    record(collector, request("/vu", 10), 1, 1);
    record(collector, request("/msg ", 10), 1, 2);
    record(collector, response("vulcan", 10, 5, 0), 2, 2);
    record(collector, response("vulcan", 10), 2, 1);
    require(completion_context(collector.snapshot(1).entries[0])->target == CompletionTarget::Root && completion_context(collector.snapshot(2).entries[0])->target == CompletionTarget::Argument, "Equal transaction IDs must stay isolated by session.");
    FingerprintCollector reordered;
    record(reordered, request("/vu", 1), 1);
    record(reordered, request("/lu", 2), 2);
    record(reordered, response("luckperms", 2), 3);
    record(reordered, response("vulcan", 1), 4);
    require(reordered.snapshot().entries.size() == 2 && std::ranges::all_of(reordered.snapshot().entries, [](const auto& row) { return row.request.has_value(); }), "Replies arriving out of order must match by transaction rather than the latest input.");
    FingerprintCollector duplicate;
    record(duplicate, request("/vu"), 1);
    record(duplicate, request("/msg "), 2);
    record(duplicate, response("vulcan"), 3);
    require(!duplicate.snapshot().entries[0].request && !find(analyze_fingerprint(duplicate.snapshot()), "anticheat.candidate", "Vulcan"), "A reused pending ID must stay ambiguous instead of attributing an older reply to newer input.");
    for (const auto& times : {std::pair<int64_t, int64_t>{1000, 30001001}, {2000, 1000}}) {
        FingerprintCollector stale;
        record(stale, request("/vu"), 1, 1, times.first);
        record(stale, response("vulcan"), 2, 1, times.second);
        require(!stale.snapshot().entries[0].request && stale.snapshot().stats.responses_unmatched == 1, "Expired or backward-time replies must retain unknown context.");
    }
    FingerprintCollector limits(FingerprintLimits{.pending_requests = 1});
    record(limits, request("/vu", 1), 1);
    record(limits, request("/lu", 2), 2);
    record(limits, response("vulcan", 1), 3);
    record(limits, response("luckperms", 2), 4);
    require(limits.snapshot().stats.requests_evicted == 1 && !limits.snapshot().entries[0].request && limits.snapshot().entries[1].request, "Pending request overflow must be bounded and reported without guessing context.");
    record(limits, request("/vu", 3), 5);
    limits.close_session(1);
    record(limits, response("vulcan", 3), 6);
    require(limits.snapshot().entries.size() == 2 && limits.snapshot().stats.responses_unmatched == 2, "Session closure must clear pending matches while retaining earlier evidence.");
    FingerprintCollector invalid;
    record(invalid, request("/vu"), 1);
    record(invalid, response("vulcan", 7, 1, 200), 2);
    require(!invalid.snapshot().entries[0].request, "A replacement range outside the input must not gain a matched context.");
}

void test_utf16_and_original_events() {
    FingerprintCollector unicode;
    record(unicode, request("/msg 😀 v"), 1);
    record(unicode, response("vulcan", 7, 8, 1), 2);
    const auto context = completion_context(unicode.snapshot().entries[0]);
    require(context && context->target == CompletionTarget::Argument && context->start == 10 && context->end == 11, "UTF-16 replacement positions must convert to UTF-8 byte boundaries including supplementary characters.");
    record(unicode, request("/msg 😀", 8), 3);
    record(unicode, response("vulcan", 8, 6, 0), 4);
    require(!unicode.snapshot().entries.back().request, "A range inside a surrogate pair must remain unclassified.");
    for (int kind = 0; kind < 4; ++kind) {
        FingerprintCollector originals;
        record(originals, request("/vu"), 1);
        const auto query = request("/msg ");
        PlayPacketEvent event;
        event.original.context = source(query, 2).context;
        event.original.identifier = query.identifier;
        event.original.payload = query.payload;
        event.sequence = 2;
        event.timestamp_unix_us = 2000;
        if (kind == 0) {
            event.injected = true;
        } else if (kind == 1) {
            event.transform = PlayPacketTransformResult::modify(query);
        } else if (kind == 2) {
            event.interception = PlayPacketInterception{2, "held", 1, 5};
        } else {
            event.original.identifier = m1tmc::v772::SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;
            event.transform = PlayPacketTransformResult::modify(query);
        }
        originals.record_play(event, 1);
        record(originals, response("vulcan"), 3);
        require(!originals.snapshot().entries[0].request, "Injected, transformed or held client traffic must invalidate pending attribution.");
    }
    FingerprintCollector events;
    const auto query = request("/vu");
    const auto answer = response("vulcan");
    for (const auto& packet : {query, answer}) {
        const auto provenance = source(packet, packet.identifier == query.identifier ? 1 : 2);
        PlayPacketEvent event;
        event.original.context = provenance.context;
        event.original.identifier = packet.identifier;
        event.original.payload = packet.payload;
        event.sequence = *provenance.play_sequence;
        event.timestamp_unix_us = provenance.timestamp_unix_us;
        event.transform = PlayPacketTransformResult::pass();
        events.record_play(event, 1);
    }
    require(events.snapshot().entries[0].request.has_value(), "Normal original Play events must reach the passive correlator without any sends.");
    for (size_t size = 0; size < query.payload.size(); ++size) {
        FingerprintCollector truncated;
        auto packet = query;
        packet.payload.resize(size);
        record(truncated, packet, 1);
        record(truncated, answer, 2);
        require(!truncated.snapshot().entries[0].request, "Truncated client requests must not create context.");
    }
    const auto budget = query.payload.size() + answer.payload.size() - 1;
    FingerprintCollector bounded(FingerprintLimits{.payload_bytes = budget});
    record(bounded, query, 1);
    record(bounded, answer, 2);
    require(bounded.snapshot().entries.empty() && bounded.snapshot().stats.skipped_packets == 1, "A paired sample must fit as a whole within the shared evidence byte budget.");
    FingerprintCollector oversized;
    record(oversized, query, 1);
    auto large = query;
    large.payload.resize(128 * 1024 + 1);
    record(oversized, large, 2);
    record(oversized, answer, 3);
    require(!oversized.snapshot().entries[0].request, "An oversized intervening request must invalidate attribution to earlier pending input.");
    FingerprintCollector malformed_reply;
    record(malformed_reply, query, 1);
    auto broken = answer;
    broken.payload.pop_back();
    record(malformed_reply, broken, 2);
    record(malformed_reply, answer, 3);
    require(!malformed_reply.snapshot().entries[0].request && malformed_reply.snapshot().stats.malformed_packets == 1, "A malformed response must not leave stale request state available for later attribution.");
}

MinecraftPacket message(string_view value, bool menu = false) {
    MinecraftPacket packet{menu ? CLIENTBOUND_OPEN_WINDOW_PACKET_IDENTIFIER : CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER, {}};
    if (menu) {
        append_varint(packet.payload, 3);
        append_varint(packet.payload, 0);
    }
    packet.payload.push_back(byte{8});
    append_nbt_string(packet.payload, value);
    if (!menu) {
        packet.payload.push_back(byte{0});
    }
    return packet;
}

void test_invalid_utf8_requests() {
    const vector<string> invalid_inputs{
        string("\x80", 1),
        string("\xc0\xaf", 2),
        string("\xc2", 1),
        string("\xe0\x80\xaf", 3),
        string("\xed\xa0\x80", 3),
        string("\xf0\x80\x80\xaf", 4),
        string("\xf4\x90\x80\x80", 4),
        string("\xf5\x80\x80\x80", 4)
    };
    for (const string& input : invalid_inputs) {
        FingerprintCollector collector;
        record(collector, request("/vu"), 1);
        const auto malformed = request(input, 8);
        require(!m1tmc::decode_completion_request(malformed, source(malformed, 2).context), "Malformed UTF-8 must not establish a completion input.");
        record(collector, malformed, 2);
        record(collector, response("vulcan"), 3);
        const auto snapshot = collector.snapshot();
        require(snapshot.stats.skipped_packets == 1 && snapshot.entries.size() == 1, "Invalid input must be reported while the original server reply remains observable.");
        require(!snapshot.entries.front().request, "Invalid client input must clear pending attribution to an earlier request.");
    }
}

void test_gameplay_and_priority() {
    FingerprintCollector collector;
    MinecraftPacket brand{CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER, {}};
    encode_string(brand.payload, "minecraft:brand");
    encode_string(brand.payload, "Paper");
    record(collector, brand, 1);
    for (uint64_t index = 0; index < 45; ++index) {
        record(collector, message("Land claimed " + std::to_string(index)), index + 2);
    }
    auto snapshot = collector.snapshot();
    require(snapshot.entries.size() == 34 && collector.find(1) && collector.find(2) && snapshot.stats.evicted_evidence == 13, "Gameplay text must stay in a bounded subset without evicting retained server-brand evidence.");
    record(collector, message("Vulcan control panel", true), 50);
    const auto report = analyze_fingerprint(collector.snapshot());
    require(find(report, "gameplay.menu_title", "Vulcan control panel") && !find(report, "anticheat.candidate", "Vulcan"), "Menu branding must remain an observation rather than proof of a plugin.");
    const auto title = collector.snapshot().entries.back();
    require(describe_fingerprint_packet(title).contains("Name: open_window") && !describe_fingerprint_packet(title).contains("Name: custom_payload"), "Menu evidence must inspect the real packet and its component structure.");
    MinecraftPacket compound{CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER, {byte{10}, byte{8}}};
    append_nbt_string(compound.payload, "text");
    append_nbt_string(compound.payload, "Claim created");
    compound.payload.push_back(byte{10});
    append_nbt_string(compound.payload, "hoverEvent");
    compound.payload.push_back(byte{8});
    append_nbt_string(compound.payload, "action");
    append_nbt_string(compound.payload, "show_text");
    compound.payload.push_back(byte{10});
    append_nbt_string(compound.payload, "contents");
    compound.payload.push_back(byte{8});
    append_nbt_string(compound.payload, "text");
    append_nbt_string(compound.payload, "vulcan");
    compound.payload.insert(compound.payload.end(), {byte{0}, byte{0}, byte{0}, byte{0}});
    record(collector, compound, 51);
    require(collector.snapshot().entries.back().value == "Claim created", "Hover and click metadata must not leak into the visible-text observation.");
    auto forged = collector.snapshot();
    forged.entries.back().value = "Vulcan";
    require(analyze_fingerprint(forged).omitted_evidence == 1 && !make_fingerprint_archive(forged), "Gameplay claims must be rederived from their original text component.");
    MinecraftPacket translated{CLIENTBOUND_SYSTEM_CHAT_PACKET_IDENTIFIER, {byte{10}, byte{8}}};
    append_nbt_string(translated.payload, "translate");
    append_nbt_string(translated.payload, "example.claim.created");
    translated.payload.insert(translated.payload.end(), {byte{0}, byte{0}});
    record(collector, translated, 52);
    require(collector.snapshot().entries.back().value == "[translate:example.claim.created]", "Translation keys must be labelled without inventing the client's localized rendering.");
    FingerprintCollector limited;
    record(limited, message(string(513, 'x')), 1);
    require(limited.snapshot().entries.empty() && limited.snapshot().stats.skipped_packets == 1, "Oversized text must be reported as skipped rather than silently presented as complete.");
    auto broken = message("test");
    broken.payload.pop_back();
    record(limited, broken, 2);
    require(limited.snapshot().entries.empty() && limited.snapshot().stats.malformed_packets == 1, "Truncated gameplay layouts must retain no unsupported evidence.");
}

void test_archive_validation_and_comparison() {
    FingerprintCollector collector;
    record(collector, request("/vu"), 1);
    record(collector, response("vulcan"), 2);
    record(collector, message("Claim menu", true), 3);
    const auto archive = make_fingerprint_archive(collector.snapshot(), 1);
    require(archive.has_value(), "A paired fixture must form a valid archive.");
    const auto encoded = encode_fingerprint_archive(*archive);
    require(encoded.has_value(), "Both original directions must export successfully.");
    const auto saved = json::parse(*encoded);
    require(saved["analysis_version"] == 4 && saved["evidence"][0]["request"]["source"]["direction"] == "client_to_server", "The new analysis version must preserve the distinct request role.");
    const auto loaded = decode_fingerprint_archive(*encoded);
    require(loaded && loaded->snapshot.entries[0].request->sample.payload == request("/vu").payload && encode_fingerprint_archive(*loaded) == encoded, "Original request, response and derived findings must round-trip deterministically.");
    for (int mutation = 0; mutation < 8; ++mutation) {
        auto changed = saved;
        auto& source = changed["evidence"][0]["request"]["source"];
        if (mutation == 0) {
            source["direction"] = "server_to_client";
        }
        if (mutation == 1) {
            source["session"] = 2;
        }
        if (mutation == 2) {
            source["protocol"] = 773;
        }
        if (mutation == 3) {
            source["play_sequence"] = 3;
        }
        if (mutation == 4) {
            source["timestamp_unix_us"] = 3000;
        }
        if (mutation == 5) {
            changed["evidence"][0]["request"]["original"]["payload_hex"] = "";
        }
        if (mutation == 6) {
            changed["analysis_version"] = 3;
        }
        if (mutation == 7) {
            changed["collector_totals"]["payload_bytes"] = response("vulcan").payload.size();
        }
        require(!decode_fingerprint_archive(changed.dump()), "Altered pairing provenance, versions or byte budgets must be rejected.");
    }
    FingerprintCollector equivalent;
    record(equivalent, request("/vu", 999), 100, 8);
    record(equivalent, response("vulcan", 999), 101, 8);
    record(equivalent, message("Claim menu", true), 102, 8);
    const auto comparison = compare_fingerprint_archives(*archive, *make_fingerprint_archive(equivalent.snapshot(), 8));
    require(comparison && std::ranges::all_of(comparison->changes, [](const auto& row) { return row.change == FingerprintChangeKind::Unchanged; }), "Transaction IDs, local sequences and source-session numbers must not create semantic differences.");
}

}

int main() {
    try {
        test_pairing_and_classification();
        test_sessions_order_and_ambiguity();
        test_utf16_and_original_events();
        test_invalid_utf8_requests();
        test_gameplay_and_priority();
        test_archive_validation_and_comparison();
        std::cout << "Fingerprint context tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
