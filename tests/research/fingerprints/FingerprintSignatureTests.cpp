// SPDX-License-Identifier: MPL-2.0

#include "CommandTestSupport.hpp"
#include "codec/VarInt.hpp"
#include "control/FingerprintInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "research/FingerprintArchive.hpp"
#include "research/FingerprintComparison.hpp"
#include "research/FingerprintSignatures.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::encode_minecraft_string;
using m1tmc::test::packet_bytes;
using m1tmc::test::require;

namespace {

using m1tmc::analyze_fingerprint;
using m1tmc::compare_fingerprint_archives;
using m1tmc::decode_fingerprint_archive;
using m1tmc::describe_fingerprint_report;
using m1tmc::encode_fingerprint_archive;
using m1tmc::FingerprintAnalysisLimits;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintConfidence;
using m1tmc::FingerprintFinding;
using m1tmc::FingerprintFindingKind;
using m1tmc::FingerprintReport;
using m1tmc::FingerprintSource;
using m1tmc::make_fingerprint_archive;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using nlohmann::json;
using std::byte;
using std::cerr;
using std::cout;
using std::exception;
using std::int32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

MinecraftPacket tree(const vector<string>& roots) {
    using m1tmc::test::commands::CommandNode;
    using m1tmc::test::commands::literal;
    using m1tmc::test::commands::root;

    vector<CommandNode> nodes{root({})};

    for (size_t index = 0; index < roots.size(); ++index) {
        nodes.front().children.push_back(static_cast<int32_t>(index + 1));
        nodes.push_back(literal(roots[index]));
    }

    return m1tmc::test::commands::tree(nodes);
}

FingerprintSource source(uint64_t session, int32_t packet, ProtocolState state = ProtocolState::Play, uint64_t sequence = 10) {
    return {
        session,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, state, PacketDirection::ServerToClient},
        packet,
        state == ProtocolState::Play ? std::optional<uint64_t>{sequence} : std::nullopt,
        static_cast<std::int64_t>(100 + sequence)
    };
}

void roots(FingerprintCollector& collector, const vector<string>& names, uint64_t session = 7, uint64_t sequence = 10) {
    const auto packet = tree(names);

    collector.record(packet.payload, source(session, packet.identifier, ProtocolState::Play, sequence));
}

void custom(FingerprintCollector& collector, string_view channel, const vector<byte>& data = {}, ProtocolState state = ProtocolState::Play, uint64_t sequence = 20) {
    auto payload = encode_minecraft_string(channel);
    payload.insert(payload.end(), data.begin(), data.end());

    collector.record(payload, source(7, state == ProtocolState::Play ? m1tmc::test::v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER : m1tmc::test::v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER, state, sequence));
}

const FingerprintFinding* find(const FingerprintReport& report, string_view key, string_view value, uint64_t session = 7) {
    const auto found = std::ranges::find_if(report.findings, [&](const auto& entry) {
        return entry.session == session &&
            entry.key == key &&
            entry.value == value;
    });

    return found == report.findings.end() ? nullptr : &*found;
}

const FingerprintFinding& finding(const FingerprintReport& report, string_view key, string_view value, uint64_t session = 7) {
    const auto* result = find(report, key, value, session);

    require(result, string("Missing candidate: ") + string(value));

    return *result;
}

json historical_report(const m1tmc::FingerprintSnapshot& snapshot) {
    FingerprintAnalysisLimits limits;
    limits.signatures = false;
    const auto report = analyze_fingerprint(snapshot, limits);
    json findings = json::array();

    for (const auto& row : report.findings) {
        findings.push_back({
            {"session", row.session},
            {"kind", m1tmc::fingerprint_finding_kind_name(row.kind)},
            {"key", row.key},
            {"value", row.value},
            {"reason", row.reason},
            {"confidence", row.confidence ? json(m1tmc::fingerprint_confidence_name(*row.confidence)) : json(nullptr)},
            {"evidence_ids", row.evidence_ids}
        });
    }

    return {
        {"analyzed_evidence", report.analyzed_evidence},
        {"omitted_evidence", report.omitted_evidence},
        {"omitted_findings", report.omitted_findings},
        {"findings", findings}
    };
}

void test_catalog_and_provenance() {
    FingerprintCollector collector;
    roots(collector, {
        "essentials:home",
        "luckperms:lp",
        "worldedit:/wand",
        "worldguard:region",
        "viaversion:viaversion",
        "grimac:grim",
        "vulcan:vulcan",
        "nocheatplus:ncp"
    });
    const auto snapshot = collector.snapshot();
    const auto report = analyze_fingerprint(snapshot);

    require(report.signature_catalog == "m18.7-1" && snapshot.entries.size() == 1, "The catalog must share the owning original tree instead of duplicating packet storage.");

    for (const string_view name : {
        "Essentials family",
        "LuckPerms",
        "WorldEdit",
        "WorldGuard",
        "ViaVersion",
        "GrimAC",
        "Vulcan",
        "NoCheatPlus"
    }) {
        const bool anticheat = name == "GrimAC" || name == "Vulcan" || name == "NoCheatPlus";
        const auto& row = finding(report, anticheat ? "anticheat.candidate" : "plugin.candidate", name);

        require(
            row.kind == FingerprintFindingKind::Inferred &&
            row.confidence == FingerprintConfidence::Medium &&
            row.evidence_ids == vector<uint64_t>{1},
            "Specific namespaces must remain candidates with exact original provenance."
        );
        require(
            row.signature_matches.size() == 1 &&
            row.signature_matches[0].signal == "command.namespace" &&
            row.signature_matches[0].source.starts_with("https://") &&
            row.signature_matches[0].evidence_ids == row.evidence_ids,
            "Each match must expose its stable ID, input signal, primary reference and sample IDs."
        );
        require(row.reason.contains("unverified") && row.reason.contains("namespace"), "Confidence and limits must be explained without claiming installation.");
    }

    require(!finding(report, "command.root", "vulcan:vulcan").confidence, "Advertised commands must remain separate from confidence-scored identity inference.");

    const auto output = describe_fingerprint_report(report, snapshot);

    require(
        output.contains("Matched command namespace: vulcan") &&
        output.contains("Command: vulcan:vulcan") &&
        output.contains("Matched command namespace: luckperms") &&
        output.contains("Command: luckperms:lp") &&
        output.contains("Reference: https://vulcanac.net/wiki/usage/commands/") &&
        !output.contains("m18.") &&
        !output.contains("vulcan.command") &&
        !output.contains("confidence") &&
        !output.contains("unverified"),
        "Console findings must link actual commands and namespaces to their references without rating or catalog text."
    );
}

void test_names_and_suggestions() {
    FingerprintCollector collector;
    roots(collector, {
        "vulcan",
        "grim",
        "luckperms",
        "home",
        "help",
        "fly",
        "alerts",
        "lp",
        "we",
        "rg",
        "plugins",
        "claims",
        "grimace",
        "supervulcan",
        "unknown:vulcan",
        "essentialsxtra:home",
        "VULCAN",
        "vulcanx:help"
    });
    const auto report = analyze_fingerprint(collector.snapshot());

    require(std::ranges::count_if(report.findings, [](const auto& row) {
                return !row.signature_matches.empty();
            }) == 3,
            "Substrings, short aliases, generic commands, unknown namespaces and different literal casing must not create signatures.");

    for (const auto& row : report.findings) {
        if (!row.signature_matches.empty()) {
            require(row.confidence == FingerprintConfidence::Low && row.reason.contains("root-command"), "Name-only hints must remain low confidence.");
        }
    }

    vector<byte> response{byte{1}, byte{0}, byte{0}, byte{3}};

    for (const string_view value : {"vulcan", "luckperms", "essentials:home"}) {
        const auto data = encode_minecraft_string(value);
        response.insert(response.end(), data.begin(), data.end());
        response.push_back(byte{0});
    }

    FingerprintCollector suggestions;

    suggestions.record(response, source(7, m1tmc::test::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER));

    const auto observed = analyze_fingerprint(suggestions.snapshot());

    require(
        observed.findings.size() == 3 &&
        std::ranges::none_of(observed.findings, [](const auto& row) {
            return !row.signature_matches.empty();
        }),
        "Uncorrelated autocomplete text may be player names or arguments and cannot identify plugins."
    );
}

void test_repetition_and_sessions() {
    FingerprintCollector collector;

    for (uint64_t index = 0; index < 50; ++index) {
        roots(collector, {"vulcan", "grim"}, 7, 10 + index);
    }

    auto report = analyze_fingerprint(collector.snapshot());

    require(finding(report, "anticheat.candidate", "Vulcan").confidence == FingerprintConfidence::Low, "Repeated name hints must not accumulate confidence.");

    roots(collector, {"vulcan", "vulcan:vulcan", "grimac:grim"}, 7, 100);
    roots(collector, {"vulcan"}, 8, 1);
    report = analyze_fingerprint(collector.snapshot());
    const auto& candidate = finding(report, "anticheat.candidate", "Vulcan");

    require(
        candidate.confidence == FingerprintConfidence::Medium &&
        candidate.evidence_ids == vector<uint64_t>({1, 2}) &&
        candidate.signature_matches.size() == 2,
        "Only a more specific signature may strengthen a candidate, while repeated matches share source IDs."
    );
    require(candidate.signature_matches[0].evidence_ids == vector<uint64_t>{2} &&
        candidate.signature_matches[1].evidence_ids == vector<uint64_t>({1, 2}),
        "Individual match provenance must remain distinct after candidate aggregation."
    );
    require(finding(report, "anticheat.candidate", "Vulcan", 8).confidence == FingerprintConfidence::Low, "Namespace evidence from another connection must never strengthen a name-only hint.");
    require(std::ranges::none_of(report.findings, [](const auto& row) {
                return row.kind == FingerprintFindingKind::Conflict;
            }),
            "Multiple anti-cheats may coexist; different plugin candidates are not contradictory software-family claims.");

    auto reversed = collector.snapshot();
    std::ranges::reverse(reversed.entries);

    require(describe_fingerprint_report(report) == describe_fingerprint_report(analyze_fingerprint(reversed)), "Signature aggregation and report order must be independent of input row order.");
}

void test_channels_and_original_validation() {
    FingerprintCollector collector;
    custom(collector, "minecraft:register", packet_bytes("bungeecord:main"), ProtocolState::Configuration);
    auto unsupported = collector.snapshot();

    for (auto& entry : unsupported.entries) {
        entry.first.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;
        entry.last.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;
    }

    require(analyze_fingerprint(unsupported).findings.empty(), "Saved evidence with an unsupported protocol must not borrow known Configuration IDs to infer server findings.");

    auto report = analyze_fingerprint(collector.snapshot());

    require(finding(report, "integration.candidate", "BungeeCord-compatible messaging").confidence == FingerprintConfidence::Low, "Registration without observed use must remain a low-confidence integration hint.");

    custom(collector, "bungeecord:main", {byte{255}, byte{0}});
    report = analyze_fingerprint(collector.snapshot());
    const auto& integration = finding(report, "integration.candidate", "BungeeCord-compatible messaging");

    require(
        integration.confidence == FingerprintConfidence::Medium &&
        integration.evidence_ids == vector<uint64_t>({2, 3}) &&
        integration.reason.contains("opaque") &&
        !find(report, "plugin.candidate", "BungeeCord"),
        "Observed channel use must preserve opaque data and avoid asserting an installed proxy."
    );

    custom(collector, "example:unknown");
    auto altered = collector.snapshot();
    altered.entries = {altered.entries.back()};
    altered.entries[0].value = "bungeecord:main";

    require(!find(analyze_fingerprint(altered), "integration.candidate", "BungeeCord-compatible messaging"), "A metadata value unsupported by its original channel bytes cannot create a signature.");

    altered.entries = {collector.snapshot().entries[1]};
    altered.entries[0].sample.payload = encode_minecraft_string("minecraft:register");
    string registration = "wrong::channel";
    registration.push_back('\0');
    registration += "bungeecord:main";
    const auto invalid = packet_bytes(registration);
    altered.entries[0].sample.payload.insert(altered.entries[0].sample.payload.end(), invalid.begin(), invalid.end());

    require(!find(analyze_fingerprint(altered), "integration.candidate", "BungeeCord-compatible messaging"), "Malformed registration lists must not support integration inference.");
}

void test_excluded_traffic_and_bounds() {
    const auto packet = tree({"vulcan:vulcan"});
    FingerprintCollector ignored;
    auto provenance = source(7, packet.identifier);
    provenance.context.direction = PacketDirection::ClientToServer;

    ignored.record(packet.payload, provenance);
    provenance = source(7, packet.identifier);
    provenance.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

    ignored.record(packet.payload, provenance);
    PlayPacketEvent event;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
    event.original.identifier = packet.identifier;
    event.original.payload = packet.payload;
    event.injected = true;
    ignored.record_play(event, 7);

    require(analyze_fingerprint(ignored.snapshot()).findings.empty(), "Client, injected and unsupported-version packets must not become server candidates.");

    FingerprintCollector collector;
    vector<string> names{"vulcan:vulcan"};

    for (size_t index = 0; index < 1050; ++index) {
        names.push_back("example" + to_string(index));
    }

    roots(collector, names);
    const auto bounded = analyze_fingerprint(collector.snapshot(), {128, 512, 2});

    require(
        bounded.findings.size() == 2 &&
        bounded.omitted_findings &&
        find(bounded, "anticheat.candidate", "Vulcan"),
        "Catalog candidates must be budgeted before large raw command listings, with omitted findings disclosed."
    );
    require(analyze_fingerprint(collector.snapshot(), {128, 512, 0}).findings.empty(), "A zero finding budget must bound signature output too.");

    FingerprintAnalysisLimits legacy;
    legacy.signatures = false;
    const auto previous = analyze_fingerprint(collector.snapshot(), legacy);

    require(previous.signature_catalog.empty() && !find(previous, "anticheat.candidate", "Vulcan"), "Historical analysis must preserve its original no-signature behavior for archive verification.");

    auto corrupted = collector.snapshot();
    corrupted.entries[0].value = "wrong tree hash";

    require(analyze_fingerprint(corrupted).findings.empty(), "Signature matching must only receive command roots validated against their owning original packet.");
}

void test_archives_and_comparison() {
    FingerprintCollector collector;
    roots(collector, {"vulcan", "essentials:home"});
    const auto archive = make_fingerprint_archive(collector.snapshot(), 7, "private-lab");

    require(archive.has_value(), "A signature fixture must produce a valid archive.");

    const auto encoded = encode_fingerprint_archive(*archive);

    require(encoded && decode_fingerprint_archive(*encoded), "Signature metadata must round-trip through original-evidence validation.");

    const auto saved = json::parse(*encoded);

    require(saved["analysis_version"] == 5 && saved["report"]["signature_catalog"] == "m18.7-1", "Signature findings need an explicit analysis and catalog version.");

    size_t index = 0;

    while (!saved["report"]["findings"][index].contains("signature_matches")) {
        ++index;
    }

    for (const string_view field : {"signature", "signal", "value", "source", "evidence_ids"}) {
        auto tampered = saved;
        auto& match = tampered["report"]["findings"][index]["signature_matches"][0];

        if (field == "evidence_ids") {
            match[string(field)] = json::array({999});
        } else {
            match[string(field)] = "forged";
        }

        require(!decode_fingerprint_archive(tampered.dump()), "Saved match metadata must be rederived from validated originals and the catalog, not trusted.");
    }

    auto old = saved;
    old["analysis_version"] = 2;
    old["report"] = historical_report(archive->snapshot);
    const auto loaded = decode_fingerprint_archive(old.dump());

    require(loaded && find(analyze_fingerprint(loaded->snapshot), "anticheat.candidate", "Vulcan"), "M18.5 exports must validate with old analysis and gain candidates when reanalyzed with the current catalog.");

    auto wrong_catalog = saved;
    wrong_catalog["report"]["signature_catalog"] = "unknown";

    require(!decode_fingerprint_archive(wrong_catalog.dump()), "Unknown catalog identifiers cannot silently accept arbitrary saved conclusions.");

    FingerprintCollector after;
    roots(after, {"vulcan:vulcan", "essentials:home"}, 8, 55);
    const auto comparison = compare_fingerprint_archives(*archive, *make_fingerprint_archive(after.snapshot(), 8));

    require(
        comparison &&
        std::ranges::any_of(comparison->changes, [](const auto& row) {
            return row.key == "anticheat.candidate" && row.change == m1tmc::FingerprintChangeKind::Changed;
        }),
        "Comparison must show stronger, differently sourced signature conclusions."
    );

    FingerprintCollector equivalent;
    roots(equivalent, {"vulcan", "essentials:home"}, 9, 99);
    const auto same = compare_fingerprint_archives(*archive, *make_fingerprint_archive(equivalent.snapshot(), 9));

    require(same && std::ranges::all_of(same->changes, [](const auto& row) {
                return row.change == m1tmc::FingerprintChangeKind::Unchanged;
            }),
            "Session numbers, counts and evidence IDs must not create semantic signature differences.");
}

}

int main(int argc, char** argv) {
    try {
        test_catalog_and_provenance();
        test_names_and_suggestions();
        test_repetition_and_sessions();
        test_channels_and_original_validation();
        test_excluded_traffic_and_bounds();
        test_archives_and_comparison();
        if (argc == 3 && string_view(argv[1]) == "--export-fixture") {
            FingerprintCollector collector;
            roots(collector, {"vulcan", "grimac:grim", "luckperms:lp", "essentials:home"});
            const auto encoded = encode_fingerprint_archive(*make_fingerprint_archive(collector.snapshot(), 7, "private-lab"));
            std::ofstream output(argv[2]);

            require(encoded.has_value() && output.is_open(), "Fixture export must be writable.");

            output << *encoded;
        }

        cout << "Fingerprint signature tests passed.\n";

        return 0;
    } catch (const exception& error) {
        cerr << error.what() << '\n';

        return 1;
    }
}
