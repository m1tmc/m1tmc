#include "research/FingerprintAnalysis.hpp"
#include "control/ConsoleCommand.hpp"
#include "control/FingerprintInspection.hpp"
#include "codec/VarInt.hpp"
#include "protocol/versions/v772/ConfigurationPacketDefinitions.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {

using m1tmc::ConsoleAction;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintConfidence;
using m1tmc::FingerprintFinding;
using m1tmc::FingerprintFindingKind;
using m1tmc::FingerprintLimits;
using m1tmc::FingerprintReport;
using m1tmc::FingerprintSource;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::analyze_fingerprint;
using m1tmc::describe_fingerprint_report;
using m1tmc::encode_varint;
using m1tmc::parse_console_command;
using nlohmann::json;
using std::byte;
using std::cerr;
using std::cout;
using std::exception;
using std::int32_t;
using std::pair;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

void require(bool condition, string_view message) {
    if (!condition) throw runtime_error(string(message));
}

vector<byte> bytes(string_view value) {
    vector<byte> result;
    for (const unsigned char character : value) result.push_back(static_cast<byte>(character));
    return result;
}

vector<byte> text(string_view value) {
    auto result = encode_varint(static_cast<int32_t>(value.size()));
    const auto data = bytes(value);
    result.insert(result.end(), data.begin(), data.end());
    return result;
}

void status(FingerprintCollector& collector, uint64_t session, const json& value) {
    FingerprintSource source;
    source.session = session;
    source.context = {772, ProtocolState::Status, PacketDirection::ServerToClient};
    collector.record(text(value.dump()), source);
}

void custom(FingerprintCollector& collector, uint64_t session, string_view channel, const vector<byte>& data = {}, ProtocolState state = ProtocolState::Configuration) {
    auto payload = text(channel);
    payload.insert(payload.end(), data.begin(), data.end());
    FingerprintSource source;
    source.session = session;
    source.context = {772, state, PacketDirection::ServerToClient};
    source.packet_id = state == ProtocolState::Configuration ? m1tmc::v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER : m1tmc::v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    collector.record(payload, source);
}

FingerprintFinding finding(const FingerprintReport& report, uint64_t session, FingerprintFindingKind kind, string_view key, string_view value) {
    const auto found = std::ranges::find_if(report.findings, [&](const auto& item) { return item.session == session && item.kind == kind && item.key == key && item.value == value; });
    require(found != report.findings.end(), "Expected finding was not produced.");
    return *found;
}

size_t count(const FingerprintReport& report, FingerprintFindingKind kind) {
    return static_cast<size_t>(std::ranges::count_if(report.findings, [&](const auto& item) { return item.kind == kind; }));
}

void test_advertised_and_observed() {
    FingerprintCollector collector;
    status(collector, 1, {{"version", {{"name", "Paper 1.21.8"}, {"protocol", 772}}}, {"enforcesSecureChat", true}});
    auto report = analyze_fingerprint(collector.snapshot());
    require(report.enabled && report.analyzed_evidence == 3 && report.omitted_evidence == 0, "All supported Status evidence must enter the report.");
    const auto claim = finding(report, 1, FingerprintFindingKind::Advertised, "status.version.name", "Paper 1.21.8");
    require(!claim.confidence && claim.evidence_ids == vector<uint64_t>{1}, "Self-reported values must not receive an installation confidence score.");
    require(finding(report, 1, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Low, "A customizable Status name must be a low-confidence hint.");
    const auto version = finding(report, 1, FingerprintFindingKind::Inferred, "minecraft.compatibility", "1.21.7 to 1.21.8");
    require(version.evidence_ids == vector<uint64_t>{2} && version.confidence == FingerprintConfidence::Low, "Shared protocol IDs must produce a compatibility range, not an exact backend release.");
    custom(collector, 2, "minecraft:brand", text("Paper"));
    custom(collector, 2, "example:unknown");
    custom(collector, 2, "minecraft:register", bytes("someplugin:channel"));
    report = analyze_fingerprint(collector.snapshot(2));
    require(finding(report, 2, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Medium, "An explicit brand token must produce a medium-confidence family hint.");
    require(!finding(report, 2, FingerprintFindingKind::Observed, "custom_payload.channel", "example:unknown").confidence, "Received channels are observations, not software estimates.");
    finding(report, 2, FingerprintFindingKind::Advertised, "minecraft:register.channel", "someplugin:channel");
    require(count(report, FingerprintFindingKind::Inferred) == 1, "Unknown namespaces must not become invented plugins or versions.");
}

void test_repetition_and_session_isolation() {
    FingerprintCollector collector;
    status(collector, 1, {{"version", {{"name", "Paper 1.21.8"}, {"protocol", 772}}}});
    custom(collector, 2, "minecraft:brand", text("Fabric"));
    auto report = analyze_fingerprint(collector.snapshot());
    require(count(report, FingerprintFindingKind::Conflict) == 0, "Different sessions must not be merged into a conflicting server identity.");
    require(finding(report, 1, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Low, "Unrelated session evidence must not strengthen Status inference.");
    for (size_t index = 0; index < 50; ++index) custom(collector, 2, "minecraft:brand", text("Fabric"));
    custom(collector, 2, "minecraft:brand", text("Fabric"), ProtocolState::Play);
    report = analyze_fingerprint(collector.snapshot());
    const auto family = finding(report, 2, FingerprintFindingKind::Inferred, "software.family", "Fabric");
    require(family.confidence == FingerprintConfidence::Medium && family.evidence_ids.size() == 2, "Repetition and Configuration/Play repeats must preserve evidence without inflating confidence.");
    custom(collector, 3, "minecraft:brand", text("Paper"));
    report = analyze_fingerprint(collector.snapshot());
    require(finding(report, 1, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Low, "A matching brand from another session cannot corroborate an earlier Status session.");
}

void test_conflicts_and_provenance() {
    FingerprintCollector collector;
    custom(collector, 2, "minecraft:brand", text("Paper"));
    custom(collector, 2, "minecraft:brand", text("Fabric"), ProtocolState::Play);
    const auto snapshot = collector.snapshot();
    const auto report = analyze_fingerprint(snapshot);
    const auto conflict = finding(report, 2, FingerprintFindingKind::Conflict, "minecraft:brand", "multiple advertised values");
    require(conflict.evidence_ids == vector<uint64_t>({2, 4}), "Conflicts must cite each original contradictory brand claim.");
    finding(report, 2, FingerprintFindingKind::Advertised, "minecraft:brand", "Paper");
    finding(report, 2, FingerprintFindingKind::Advertised, "minecraft:brand", "Fabric");
    require(finding(report, 2, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Low, "Contradictory family claims must reduce confidence.");
    require(finding(report, 2, FingerprintFindingKind::Inferred, "software.family", "Fabric").confidence == FingerprintConfidence::Low, "Every conflicting candidate must be weakened, including the most recent.");
    require(finding(report, 2, FingerprintFindingKind::Conflict, "software.family", "multiple candidates").evidence_ids == conflict.evidence_ids, "Family conflict evidence must be deduplicated and complete.");
    require(collector.snapshot().entries[1].value == "Paper" && collector.snapshot().entries[3].value == "Fabric", "Analysis must leave retained original evidence intact.");
    require(describe_fingerprint_report(report) == describe_fingerprint_report(analyze_fingerprint(snapshot)), "Report order and confidence must be deterministic.");
}

void test_changed_claims() {
    FingerprintCollector collector;
    status(collector, 1, {{"version", {{"name", "Paper 1.21.7"}, {"protocol", 772}}}, {"enforcesSecureChat", true}});
    status(collector, 1, {{"version", {{"name", "Paper 1.21.8"}, {"protocol", 773}}}, {"enforcesSecureChat", false}});
    const auto report = analyze_fingerprint(collector.snapshot());
    require(count(report, FingerprintFindingKind::Conflict) == 3, "Changed version names, protocol IDs and policy claims must remain visible.");
    require(finding(report, 1, FingerprintFindingKind::Inferred, "software.family", "Paper").confidence == FingerprintConfidence::Low, "Different version suffixes must not become incompatible family candidates.");
    custom(collector, 2, "minecraft:brand", text("Paper configuration"));
    custom(collector, 2, "minecraft:brand", text("Paper play"), ProtocolState::Play);
    const auto brands = analyze_fingerprint(collector.snapshot(2));
    require(count(brands, FingerprintFindingKind::Conflict) == 1 && count(brands, FingerprintFindingKind::Inferred) == 1, "Brand spelling changes must be reported without inventing a family conflict.");
}

void test_token_boundaries_and_unknowns() {
    for (const string_view value : {"Paperwork", "not Paper", "paper.example", "example:paper", "paper-work", "Forgecraft", "my Fabric", "", "\033[31mPaper"}) {
        FingerprintCollector collector;
        custom(collector, 1, "minecraft:brand", text(value));
        require(count(analyze_fingerprint(collector.snapshot()), FingerprintFindingKind::Inferred) == 0, "Substrings and unknown brands must not become software-family findings.");
    }
    for (const string_view value : {"Paper", "PAPER", " Paper ", "Paper 1.21.8", "Paper/1.21.8", "Paper-1.21.8", "Paper(compatible)"}) {
        FingerprintCollector collector;
        custom(collector, 1, "minecraft:brand", text(value));
        finding(analyze_fingerprint(collector.snapshot()), 1, FingerprintFindingKind::Inferred, "software.family", "Paper");
    }
    for (const auto& [brand, family] : vector<pair<string_view, string_view>>{{"Purpur", "Purpur"}, {"Spigot", "Spigot"}, {"CraftBukkit", "CraftBukkit"}, {"Bukkit", "Bukkit"}, {"fabric-loader", "Fabric"}, {"Forge", "Forge"}, {"NeoForge", "NeoForge"}, {"quilt-loader", "Quilt"}, {"vanilla", "Vanilla-compatible"}}) {
        FingerprintCollector collector;
        custom(collector, 1, "minecraft:brand", text(brand));
        finding(analyze_fingerprint(collector.snapshot()), 1, FingerprintFindingKind::Inferred, "software.family", family);
    }
    FingerprintCollector collector;
    status(collector, 1, {{"version", {{"name", "Custom"}, {"protocol", 773}}}});
    const auto report = analyze_fingerprint(collector.snapshot());
    require(count(report, FingerprintFindingKind::Inferred) == 0, "Unknown advertised protocols and handshake 772 must not imply a backend release.");
}

void test_partial_coverage_and_bounds() {
    FingerprintLimits limits;
    limits.evidence = 2;
    FingerprintCollector collector(limits);
    custom(collector, 1, "minecraft:brand", text("Paper"));
    custom(collector, 1, "minecraft:brand", text("Fabric"), ProtocolState::Play);
    const auto snapshot = collector.snapshot();
    require(describe_fingerprint_report(analyze_fingerprint(snapshot)).find("coverage is partial") != string::npos, "Evicted claims must prevent an apparently complete fingerprint.");
    auto report = analyze_fingerprint(snapshot, {1, 512});
    require(report.analyzed_evidence == 1 && report.omitted_evidence == 1, "Analysis must bound processed evidence and expose omitted rows.");
    report = analyze_fingerprint(snapshot, {128, 3});
    require(report.analyzed_evidence == 0 && report.omitted_evidence == 2 && report.findings.empty(), "Overlong values must be omitted, not truncated into misleading findings.");
    auto invalid = snapshot;
    invalid.entries.front().first.context.direction = PacketDirection::ClientToServer;
    invalid.entries.back().last.session = 99;
    report = analyze_fingerprint(invalid);
    require(report.analyzed_evidence == 0 && report.omitted_evidence == 2, "Unusable provenance must not contribute findings.");
    report = analyze_fingerprint(snapshot, {0, 512});
    require(report.findings.empty() && report.omitted_evidence == 2, "A zero evidence budget must disable analysis without concealing omissions.");
}

void test_commands_and_display() {
    const auto all = parse_console_command("fingerprint-evidence"), selected = parse_console_command("fingerprint-evidence 2");
    require(all && all->action == ConsoleAction::FingerprintEvidence && !all->session, "Raw evidence must remain available separately from inference.");
    require(selected && selected->session == 2, "Evidence inspection must accept closed-session numbers.");
    for (const string_view value : {"fingerprint-evidence 0", "fingerprint-evidence -1", "fingerprint-evidence two", "fingerprint-evidence 2 extra", "fingerprint-evidence 18446744073709551616"}) require(!parse_console_command(value), "Invalid evidence command arguments must be rejected.");
    FingerprintCollector collector;
    custom(collector, 1, "minecraft:brand", text("Paper\n\033[31m"));
    const auto output = describe_fingerprint_report(analyze_fingerprint(collector.snapshot()));
    require(output.find("Paper\\n\\u001b[31m") != string::npos && output.find('\033') == string::npos, "Advertised values must not inject terminal control sequences.");
    require(output.find("inferred software.family=\"Paper\" confidence=medium evidence=2") != string::npos, "Findings must display confidence and the original supporting evidence ID.");
    require(describe_fingerprint_report(analyze_fingerprint({})).find("disabled") != string::npos, "Disabled collection must remain distinct from an enabled empty report.");
    require(describe_fingerprint_report(analyze_fingerprint(FingerprintCollector{}.snapshot())).find("No retained evidence") != string::npos, "An empty report must explain how to obtain Status evidence.");
}

}

int main() {
    try {
        test_advertised_and_observed();
        test_repetition_and_session_isolation();
        test_conflicts_and_provenance();
        test_changed_claims();
        test_token_boundaries_and_unknowns();
        test_partial_coverage_and_bounds();
        test_commands_and_display();
        cout << "Fingerprint analysis tests passed.\n";
        return 0;
    } catch (const exception& error) {
        cerr << error.what() << '\n';
        return 1;
    }
}
