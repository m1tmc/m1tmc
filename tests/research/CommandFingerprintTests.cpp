// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "control/FingerprintInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintComparison.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::analyze_fingerprint;
using m1tmc::command_namespace;
using m1tmc::CommandEvidenceStatus;
using m1tmc::compare_fingerprint_archives;
using m1tmc::decode_command_evidence;
using m1tmc::decode_fingerprint_archive;
using m1tmc::decode_packet_structure;
using m1tmc::describe_fingerprint_packet;
using m1tmc::describe_fingerprint_report;
using m1tmc::encode_fingerprint_archive;
using m1tmc::encode_varint;
using m1tmc::FingerprintChangeKind;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintFinding;
using m1tmc::FingerprintFindingKind;
using m1tmc::FingerprintSource;
using m1tmc::make_fingerprint_archive;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using m1tmc::test::v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER;
using m1tmc::test::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
using nlohmann::json;
using std::byte;
using std::int32_t;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

const PacketContext CONTEXT{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};

void append_varint(vector<byte>& payload, int32_t value) {
    const auto bytes = encode_varint(value);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

void encode_string(vector<byte>& payload, string_view value) {
    append_varint(payload, static_cast<int32_t>(value.size()));
    for (const unsigned char character : value) {
        payload.push_back(static_cast<byte>(character));
    }
}

struct Node {
    unsigned char flags = 0;
    vector<int32_t> children;
    string name;
    int32_t redirect = 0;
    int32_t parser = 0;
    vector<byte> properties;
    string suggestion_type;
};

Node root(vector<int32_t> children) {
    Node node;
    node.children = std::move(children);
    return node;
}

Node literal(string name, vector<int32_t> children = {}) {
    Node node;
    node.flags = 1;
    node.name = std::move(name);
    node.children = std::move(children);
    return node;
}

Node argument(int32_t parser, vector<byte> properties = {}) {
    Node node;
    node.flags = 2;
    node.name = "value";
    node.parser = parser;
    node.properties = std::move(properties);
    return node;
}

MinecraftPacket tree(const vector<Node>& nodes, int32_t root_index = 0) {
    MinecraftPacket packet{CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, static_cast<int32_t>(nodes.size()));
    for (const auto& node : nodes) {
        packet.payload.push_back(static_cast<byte>(node.flags));
        append_varint(packet.payload, static_cast<int32_t>(node.children.size()));
        for (const auto child : node.children) {
            append_varint(packet.payload, child);
        }
        if (node.flags & 8) {
            append_varint(packet.payload, node.redirect);
        }
        if ((node.flags & 3) != 0) {
            encode_string(packet.payload, node.name);
        }
        if ((node.flags & 3) == 2) {
            append_varint(packet.payload, node.parser);
            packet.payload.insert(packet.payload.end(), node.properties.begin(), node.properties.end());
            if (node.flags & 16) {
                encode_string(packet.payload, node.suggestion_type);
            }
        }
    }
    append_varint(packet.payload, root_index);
    return packet;
}

MinecraftPacket suggestions(const vector<string>& values, int32_t transaction = 7, bool tooltip = false, int32_t start = 1, int32_t length = 0) {
    MinecraftPacket packet{CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER, {}};
    append_varint(packet.payload, transaction);
    append_varint(packet.payload, start);
    append_varint(packet.payload, length);
    append_varint(packet.payload, static_cast<int32_t>(values.size()));
    for (const auto& value : values) {
        encode_string(packet.payload, value);
        packet.payload.push_back(tooltip ? byte{1} : byte{0});
        if (tooltip) {
            packet.payload.insert(packet.payload.end(), {byte{8}, byte{0}, byte{4}, byte{'h'}, byte{'i'}, byte{'n'}, byte{'t'}});
        }
    }
    return packet;
}

FingerprintSource source(int32_t packet_id, uint64_t session = 1, uint64_t sequence = 1) {
    return {session, CONTEXT, packet_id, sequence, static_cast<std::int64_t>(sequence * 100)};
}

void record(FingerprintCollector& collector, const MinecraftPacket& packet, uint64_t session = 1, uint64_t sequence = 1) {
    collector.record(packet.payload, source(packet.identifier, session, sequence));
}

bool finding(const m1tmc::FingerprintReport& report, string_view key, string_view value) {
    return std::ranges::any_of(report.findings, [&](const auto& entry) { return entry.key == key && entry.value == value; });
}

void test_root_graph_and_provenance() {
    auto alias = literal("alias");
    alias.flags |= 8;
    alias.redirect = 1;
    auto parameter = argument(5, {byte{0}});
    parameter.name = "vulcan";
    const auto packet = tree({literal("vulcan"), literal("essentials:home", {4}), alias, root({1, 2, 5}), parameter, literal("help")}, 3);
    const auto decoded = decode_command_evidence(packet, CONTEXT);

    require(decoded.status == CommandEvidenceStatus::Complete && decoded.nodes == 6 && decoded.root_index == 3 &&
            decoded.roots == vector<string>{"alias", "essentials:home", "help"},
        "Only literal children of the declared root must become command findings.");

    FingerprintCollector collector;
    record(collector, packet, 4, 12);
    record(collector, packet, 4, 19);
    auto snapshot = collector.snapshot(4);

    require(snapshot.entries.size() == 1 && snapshot.entries[0].observations == 2 && snapshot.stats.payload_bytes == packet.payload.size(),
        "One owning sample must cover the entire command tree and repeat observations.");

    const auto& evidence = snapshot.entries[0];

    require(evidence.first.play_sequence == 12 && evidence.last.play_sequence == 19 && evidence.sample.payload == packet.payload,
        "Tree evidence must preserve first original and last sequence provenance.");

    const auto report = analyze_fingerprint(snapshot);

    require(
        finding(report, "command.root", "essentials:home") && finding(report, "command.namespace", "essentials") && !finding(report, "command.root", "vulcan"),
        "Namespaces must come from root literals, not argument labels or orphan nodes.");

    const bool valid_provenance = std::ranges::all_of(report.findings, [](const FingerprintFinding& row) {
        if (row.evidence_ids != vector<uint64_t>{1} || row.session != 4) {
            return false;
        }
        if (row.key == "plugin.candidate") {
            return row.value == "Essentials family" && row.confidence == m1tmc::FingerprintConfidence::Medium;
        }
        return !row.confidence && row.kind != FingerprintFindingKind::Inferred;
    });

    require(valid_provenance, "Root exposure must preserve its provenance and keep catalog candidates separate from advertised facts.");

    const auto description = describe_fingerprint_packet(evidence);

    require(description.contains("Name: declare_commands") && description.contains("root index: 3") && description.contains("essentials:home") &&
            !description.contains("Name: custom_payload"),
        "Tree inspection must identify the actual packet type.");

    record(collector, tree({root({1}), literal("essentials:home")}), 5, 1);

    require(analyze_fingerprint(collector.snapshot(5)).findings.front().session == 5 && collector.snapshot(4).entries.size() == 1,
        "Command evidence must stay scoped to each connection.");
    require(command_namespace("essentials:home") == "essentials" && command_namespace("help").empty() && command_namespace(":help").empty() &&
            command_namespace("A:help").empty() && command_namespace("a:b:c").empty(),
        "Only valid namespace prefixes may become observed namespace findings.");

    snapshot.entries.front().value = "unsupported tree";

    require(analyze_fingerprint(snapshot).findings.empty(), "Tree summaries must agree with their original bytes before contributing findings.");
}

void test_all_argument_layouts() {
    for (int32_t parser = 0; parser <= 56; ++parser) {
        vector<byte> properties;
        if (parser >= 1 && parser <= 4) {
            properties.push_back(byte{0});
        }
        if (parser == 5) {
            append_varint(properties, 2);
        }
        if (parser == 6 || parser == 31) {
            properties.push_back(byte{0});
        }
        if (parser == 43) {
            properties.resize(4);
        }
        if (parser >= 44 && parser <= 48) {
            encode_string(properties, "minecraft:entity_type");
        }
        auto node = argument(parser, properties);
        node.flags |= 16 | 32;
        node.suggestion_type = "minecraft:ask_server";
        const auto decoded = decode_command_evidence(tree({root({1}), literal("test", {2}), node}), CONTEXT);

        require(decoded.status == CommandEvidenceStatus::Complete && decoded.roots == vector<string>{"test"},
            "Every mapped protocol-772 argument parser must preserve node boundaries.");
    }
    auto loop = literal("alias");
    loop.flags |= 8;
    loop.redirect = 0;

    require(decode_command_evidence(tree({root({1}), loop}), CONTEXT).status == CommandEvidenceStatus::Complete,
        "Redirects back to the root must terminate without recursive traversal.");

    const auto long_name = "namespace:" + string(150, 'x') + "é";
    const auto decoded = decode_command_evidence(tree({root({1}), literal(long_name)}), CONTEXT);

    require(decoded.status == CommandEvidenceStatus::Complete && decoded.roots.front() == long_name,
        "Names must come from complete UTF-8 fields rather than the schema decoder's 64-byte display preview.");

    const auto repeated = decode_command_evidence(tree({root(vector<int32_t>(4096, 1)), literal(string(32000, 'x'))}), CONTEXT);

    require(repeated.status == CommandEvidenceStatus::Complete && repeated.roots.size() == 1,
        "Repeated root references must not multiply copies of a long literal.");
}

void test_suggestions_and_untrusted_contexts() {
    const auto packet = suggestions({"Alice", "vulcan", "essentials:home", "vulcan", "value with spaces"}, 45, true, 4, 3);
    const auto decoded = decode_command_evidence(packet, CONTEXT);

    require(decoded.status == CommandEvidenceStatus::Complete && decoded.transaction_id == 45 && decoded.start == 4 && decoded.length == 3 &&
            decoded.suggestions.size() == 4,
        "Autocomplete text and replacement metadata must decode alongside NBT tooltips.");

    FingerprintCollector collector;
    record(collector, packet);
    record(collector, suggestions({"vulcan"}, 46), 1, 2);
    const auto snapshot = collector.snapshot();

    require(snapshot.entries.size() == 4, "Repeated suggestion values must deduplicate within their source session.");

    const auto vulcan = std::ranges::find(snapshot.entries, string{"vulcan"}, &m1tmc::FingerprintEvidence::value);

    require(vulcan != snapshot.entries.end() && vulcan->observations == 2 && vulcan->sample.payload == packet.payload,
        "Suggestion evidence must own its first packet even when later responses have different transaction IDs.");

    const auto report = analyze_fingerprint(snapshot);

    require(finding(report, "command.suggestion", "Alice") && !finding(report, "command.root", "vulcan") && !finding(report, "command.namespace", "essentials"),
        "Suggestion text alone must not become a command, namespace or installed-plugin assertion.");
    require(describe_fingerprint_packet(*vulcan).contains("Transaction: 45") && describe_fingerprint_packet(*vulcan).contains("Tooltips remain"),
        "Suggestion inspection must retain the first response context and identify opaque tooltip storage.");

    PlayPacketEvent event;
    event.original.context = CONTEXT;
    event.original.identifier = packet.identifier;
    event.original.payload = packet.payload;
    event.sequence = 5;
    FingerprintCollector ignored;
    event.original.context.direction = PacketDirection::ClientToServer;
    ignored.record_play(event, 1);
    event.original.context = CONTEXT;
    event.injected = true;
    ignored.record_play(event, 1);
    event.injected = false;
    event.original.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;
    ignored.record_play(event, 1);
    event.original.context = CONTEXT;
    event.original.context.state = ProtocolState::Configuration;
    ignored.record_play(event, 1);

    require(ignored.snapshot().stats.relevant_packets == 0 && ignored.snapshot().entries.empty(),
        "Client, injected, wrong-version and wrong-state traffic must not become server fingerprints.");

    event.original.context = CONTEXT;
    ignored.record_play(event, 1);

    require(ignored.snapshot().entries.size() == 4, "Normal original Play events must collect suggestions.");
}

void test_malformed_and_limits() {
    const auto packet = tree({root({1}), literal("vulcan", {2}), argument(5, {byte{0}})});
    for (size_t size = 0; size < packet.payload.size(); ++size) {
        auto truncated = packet;
        truncated.payload.resize(size);
        FingerprintCollector collector;
        record(collector, truncated);

        require(collector.snapshot().entries.empty(), "Truncated trees must never leak a guessed partial root command.");
    }
    for (const auto& broken : {tree({root({9}), literal("vulcan")}), tree({root({1}), argument(0)}), tree({root({1}), literal("vulcan")}, 1),
             tree({root({1}), literal(string(1, static_cast<char>(0xff)))}), suggestions({"vulcan"}, 1, false, -1),
             suggestions({"vulcan"}, 1, false, 2147483647, 1)}) {
        FingerprintCollector collector;
        record(collector, broken);

        require(collector.snapshot().entries.empty() && collector.snapshot().stats.malformed_packets,
            "Invalid references, root kinds, text and suggestion ranges must be reported as malformed.");
    }
    auto extra = packet;
    extra.payload.push_back(byte{0});

    require(decode_command_evidence(extra, CONTEXT).status == CommandEvidenceStatus::Malformed, "Trailing bytes must invalidate command evidence.");

    FingerprintCollector unknown;
    record(unknown, tree({root({1}), literal("test", {2}), argument(99)}));

    require(unknown.snapshot().entries.empty() && unknown.snapshot().stats.skipped_packets == 1,
        "Unknown argument layouts must be skipped without guessing their wire size.");

    vector<Node> many{root({})};
    for (int32_t index = 1; index < 1050; ++index) {
        many[0].children.push_back(index);
        many.push_back(literal("plugin:command" + std::to_string(index)));
    }
    FingerprintCollector bounded;
    const auto large = tree(many);
    record(bounded, large);
    const auto snapshot = bounded.snapshot();

    require(snapshot.entries.size() == 1 && snapshot.stats.payload_bytes == large.payload.size(),
        "Large root sets must use one packet sample rather than copying the tree per command.");

    const auto report = analyze_fingerprint(snapshot);

    require(report.findings.size() <= 1024 && report.omitted_findings && describe_fingerprint_report(report).contains("coverage is partial"),
        "Findings must be bounded and disclose omitted command coverage.");

    const auto small = analyze_fingerprint(snapshot, {128, 512, 3});

    require(small.findings.size() == 3 && small.omitted_findings, "Custom finding budgets must preserve explicit partial coverage.");

    vector<byte> brand;
    encode_string(brand, "minecraft:brand");
    encode_string(brand, "Paper");
    record(bounded, {24, brand}, 1, 2);

    require(finding(analyze_fingerprint(bounded.snapshot()), "software.family", "Paper"),
        "Large command lists must leave advertised software findings available within the report budget.");

    FingerprintCollector long_values;
    record(long_values, suggestions({string(513, 'x')}));

    require(long_values.snapshot().entries.empty() && long_values.snapshot().stats.rejected_signals == 1,
        "Overlong suggestion values must be rejected rather than truncated.");

    auto too_many = suggestions(vector<string>(4097, "x"));
    FingerprintCollector limited;
    record(limited, too_many);

    require(limited.snapshot().entries.empty() && limited.snapshot().stats.skipped_packets,
        "Array budgets must stop large suggestion lists before allocating unbounded field trees.");
}

void test_archives_and_comparison() {
    FingerprintCollector before, after;
    record(before, tree({root({1}), literal("essentials:home")}));
    record(after, tree({root({1}), literal("vulcan:alerts")}), 8);
    const auto original = *make_fingerprint_archive(before.snapshot(), 1, "server:25565");
    const auto encoded = encode_fingerprint_archive(original);

    require(encoded.has_value(), "Command tree originals and derived findings must export.");

    const auto loaded = decode_fingerprint_archive(*encoded);

    require(loaded && loaded->snapshot.entries.front().sample.payload == original.snapshot.entries.front().sample.payload &&
            finding(analyze_fingerprint(loaded->snapshot), "command.namespace", "essentials"),
        "Saved trees must reconstruct the same command findings from original bytes.");

    const auto comparison = compare_fingerprint_archives(*loaded, *make_fingerprint_archive(after.snapshot(), 8));

    require(comparison &&
            std::ranges::any_of(
                comparison->changes, [](const auto& change) { return change.key == "command.root" && change.change == FingerprintChangeKind::Changed; }),
        "Session comparison must show changed command exposure without identifying plugin installation.");

    auto tampered = json::parse(*encoded);
    tampered["evidence"][0]["value"] = "forged tree";

    require(!decode_fingerprint_archive(tampered.dump()), "Tree hashes and summaries must be revalidated against original packet bytes.");

    tampered = json::parse(*encoded);
    tampered["report"]["findings"][0]["value"] = "invented plugin";

    require(!decode_fingerprint_archive(tampered.dump()), "Saved findings must remain derived from validated originals.");

    tampered = json::parse(*encoded);
    tampered["analysis_version"] = 1;
    tampered["report"].erase("omitted_findings");

    require(!decode_fingerprint_archive(tampered.dump()), "Old analysis versions must not silently accept newly introduced command signals.");

    FingerprintCollector legacy;
    vector<byte> status;
    encode_string(status, R"({"version":{"name":"Paper","protocol":772}})");
    legacy.record(status, {2, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Status, PacketDirection::ServerToClient}, 0, {}, 100});
    auto old = json::parse(*encode_fingerprint_archive(*make_fingerprint_archive(legacy.snapshot(), 2)));
    old["analysis_version"] = 1;
    old["report"].erase("omitted_findings");
    old["report"].erase("signature_catalog");
    const auto old_loaded = decode_fingerprint_archive(old.dump());

    require(old_loaded && finding(analyze_fingerprint(old_loaded->snapshot), "software.family", "Paper"),
        "M18.4 files must stay readable with the same original findings.");

    record(legacy, suggestions({"vulcan", "Alice"}), 2);
    const auto saved = encode_fingerprint_archive(*make_fingerprint_archive(legacy.snapshot(), 2));

    require(saved && decode_fingerprint_archive(*saved), "Autocomplete originals must survive archive revalidation too.");
}

void test_large_payload_and_performance() {
    vector<Node> nodes{root({1}), literal("visible", {2})};
    for (int32_t index = 2; index < 1000; ++index) {
        nodes.push_back(literal("argument" + string(62, 'x')));
    }
    const auto packet = tree(nodes);

    require(packet.payload.size() > 65536 && packet.payload.size() < 128 * 1024, "Large fixture must exercise fingerprint-specific packet limits.");
    require(decode_packet_structure(packet, CONTEXT).status == StructuredDecodeStatus::Partial &&
            decode_command_evidence(packet, CONTEXT).status == CommandEvidenceStatus::Complete,
        "Default inspection must remain bounded at 64 KiB while fingerprinting can inspect a 128 KiB tree.");

    FingerprintCollector collector;
    record(collector, packet);
    const auto start = std::chrono::steady_clock::now();
    for (int index = 0; index < 5; ++index) {
        require(finding(analyze_fingerprint(collector.snapshot()), "command.root", "visible"), "Large received trees must retain their actual root command.");
    }
    std::cout << "Five large-tree analyses: " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()
              << " ms\n";
}

}

int main() {
    try {
        test_root_graph_and_provenance();
        test_all_argument_layouts();
        test_suggestions_and_untrusted_contexts();
        test_malformed_and_limits();
        test_archives_and_comparison();
        test_large_payload_and_performance();
        std::cout << "Command fingerprint tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
