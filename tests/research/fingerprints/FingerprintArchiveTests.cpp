// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "control/FingerprintFiles.hpp"
#include "control/FingerprintInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/FingerprintComparison.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::encode_minecraft_string;
using m1tmc::test::require;

namespace {

using m1tmc::compare_fingerprint_archives;
using m1tmc::decode_fingerprint_archive;
using m1tmc::describe_fingerprint_comparison;
using m1tmc::describe_fingerprint_packet;
using m1tmc::encode_fingerprint_archive;
using m1tmc::FingerprintArchive;
using m1tmc::FingerprintChangeKind;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintComparison;
using m1tmc::FingerprintFindingKind;
using m1tmc::FingerprintSource;
using m1tmc::load_fingerprint_archive;
using m1tmc::make_fingerprint_archive;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::save_fingerprint_archive;
using nlohmann::json;
using std::byte;
using std::ostringstream;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;
using std::filesystem::path;

FingerprintSource source(uint64_t session, ProtocolState state, uint64_t sequence = 0) {
    FingerprintSource result{
        session,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, state, PacketDirection::ServerToClient},
        state == ProtocolState::Status ? 0 : state == ProtocolState::Configuration ? 1 : 24,
        {},
        100
    };

    if (state == ProtocolState::Play) {
        result.play_sequence = sequence;
    }

    return result;
}

void brand(FingerprintCollector& collector, uint64_t session, string_view name, ProtocolState state = ProtocolState::Configuration, uint64_t sequence = 0) {
    auto payload = encode_minecraft_string("minecraft:brand");
    const auto data = encode_minecraft_string(name);
    payload.insert(payload.end(), data.begin(), data.end());

    collector.record(payload, source(session, state, sequence));
}

void channel(FingerprintCollector& collector, uint64_t session, string_view name) {
    auto payload = encode_minecraft_string(name);
    payload.insert(payload.end(), {byte{255}, byte{0}, byte{128}});

    collector.record(payload, source(session, ProtocolState::Play, 19));
}

FingerprintArchive archive(string_view name = "Paper", uint64_t session = 1) {
    FingerprintCollector collector;
    const json status{
        {"version", {{"name", string(name) + " 1.21.8"}, {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8}}},
        {"enforcesSecureChat", true},
        {"description", "original status"}
    };

    collector.record(encode_minecraft_string(status.dump()), source(session, ProtocolState::Status));
    brand(collector, session, name);
    brand(collector, session, name, ProtocolState::Play, 17);
    channel(collector, session, "example:opaque");

    return *make_fingerprint_archive(collector.snapshot(), session, "server:25565");
}

const m1tmc::FingerprintChange* find_change(const FingerprintComparison& comparison, FingerprintFindingKind kind, string_view key) {
    const auto found = std::ranges::find_if(comparison.changes, [&](const auto& change) {
        return change.kind == kind && change.key == key;
    });

    return found == comparison.changes.end() ? nullptr : &*found;
}

struct ArchiveDirectoryFixture {
    path directory = std::filesystem::temp_directory_path() / ("m1tmc-fingerprint-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    ArchiveDirectoryFixture() {
        std::filesystem::create_directory(directory);
    }

    ~ArchiveDirectoryFixture() {
        std::error_code error;

        std::filesystem::remove_all(directory, error);
    }
};

void test_reported_player_counts() {
    FingerprintCollector collector;
    const auto payload = encode_minecraft_string(R"({"players":{"online":12,"max":100}})");

    collector.record(payload, source(1, ProtocolState::Status));
    auto changed = source(1, ProtocolState::Status);
    changed.timestamp_unix_us = 200;

    collector.record(encode_minecraft_string(R"({"players":{"online":13,"max":100}})"), changed);
    collector.record(encode_minecraft_string(R"({"players":{"online":-1,"max":"100"}})"), changed);

    const auto snapshot = collector.snapshot();
    const auto report = m1tmc::analyze_fingerprint(snapshot);

    require(
        snapshot.entries.size() == 3 &&
        report.findings.size() == 3 &&
        std::ranges::all_of(report.findings, [](const auto& finding) {
            return finding.kind == FingerprintFindingKind::Advertised;
        }),
        "Valid reported player counts must remain historical server claims; changing counts are not conflicting software evidence."
    );

    const auto original = make_fingerprint_archive(snapshot, 1);

    require(original.has_value(), "Reported population evidence must retain valid original packet provenance.");

    const auto encoded = encode_fingerprint_archive(*original);

    require(encoded.has_value(), "Reported population evidence must be exportable.");

    const auto truncated = decode_fingerprint_archive(R"({"target":"private value)");
    require(!truncated && !truncated.error().contains("private value"), "Invalid JSON diagnostics must not quote the target.");

    const auto decoded = decode_fingerprint_archive(*encoded);

    require(
        decoded &&
        decoded->snapshot.entries.front().sample.payload == payload &&
        json::parse(*encoded)["analysis_version"] == 5,
        "Reported counts must survive archival validation with the actual original Status bytes."
    );

    auto forged = json::parse(*encoded);
    forged["evidence"][0]["value"] = "900";

    require(!decode_fingerprint_archive(forged.dump()), "Count evidence must be revalidated against the original packet, not trusted from archive values.");
}

void test_round_trip_and_originals() {
    FingerprintCollector collector;

    const json first_status{
        {"version", {{"name", "Paper"}, {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8}}},
        {"description", "first description"}
    };

    collector.record(encode_minecraft_string(first_status.dump()), source(1, ProtocolState::Status));

    auto later = source(1, ProtocolState::Status);
    later.timestamp_unix_us = 50;

    const json later_status{
        {"version", {{"name", "Paper"}, {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8}}},
        {"description", "later description"}
    };

    collector.record(encode_minecraft_string(later_status.dump()), later);

    brand(collector, 2, "Paper");
    brand(collector, 2, "Paper", ProtocolState::Play, 10);
    channel(collector, 2, "example:opaque");
    const auto original = *make_fingerprint_archive(collector.snapshot(), 0, "server:25565");
    const auto encoded = encode_fingerprint_archive(original);

    require(encoded.has_value(), "Export must accept actual collector evidence.");

    const auto decoded = decode_fingerprint_archive(*encoded);

    require(decoded && *encode_fingerprint_archive(*decoded) == *encoded, "Archive round trips must preserve samples, statistics, metadata and findings exactly.");

    const auto first = describe_fingerprint_packet(decoded->snapshot.entries.front());

    require(
        first.contains("first description") &&
        !first.contains("later description") &&
        first.contains("observations=2") &&
        first.contains("timestamp_unix_us=50"),
        "First sample and last provenance must survive export without assuming wall-clock monotonicity."
    );
    require(decoded->snapshot.entries.back().sample.payload.back() == byte{128}, "Unknown inner channel bytes must remain opaque and exact.");

    const auto scoped = make_fingerprint_archive(original.snapshot, 2, original.target);

    require(
        scoped &&
        scoped->snapshot.stats.evidence == original.snapshot.stats.evidence &&
        std::ranges::all_of(scoped->snapshot.entries, [](const auto& row) {
            return row.first.session == 2;
        }),
        "Session exports must retain global coverage totals and filter only evidence rows."
    );
    require(!make_fingerprint_archive(original.snapshot, 999), "Missing retained sessions must not silently export an empty selected snapshot.");
    require(!make_fingerprint_archive({}), "Disabled collection must not masquerade as an empty recorded sample.");
}

void test_rejected_files() {
    const auto original = json::parse(*encode_fingerprint_archive(archive()));
    auto legacy = original;
    legacy["analysis_version"] = 4;

    require(decode_fingerprint_archive(legacy.dump()).has_value(), "Existing analysis-version-4 archives must retain validated import compatibility.");

    const auto rejected = [&original](auto mutate) {
        auto changed = original;
        mutate(changed);

        require(!decode_fingerprint_archive(changed.dump()), "Malformed or unsupported archives must be rejected.");
    };
    rejected([](json& document) {
        document["schema_version"] = 2;
    });
    rejected([](json& document) {
        document["analysis_version"] = 6;
    });
    rejected([](json& document) {
        document["schema_version"] = 1.0;
    });
    rejected([](json& document) {
        document["session_scope"] = -1;
    });
    rejected([](json& document) {
        document["session_scope"] = 2;
    });
    rejected([](json& document) {
        document["saved_at_unix_us"] = -1;
    });
    rejected([](json& document) {
        document["target"] = string(513, 'x');
    });
    rejected([](json& document) {
        document["evidence"][1]["id"] = document["evidence"][0]["id"];
    });
    rejected([](json& document) {
        document["evidence"][0]["value"] = "Purpur";
    });
    rejected([](json& document) {
        document["evidence"][0]["signal"] = "unknown";
    });
    rejected([](json& document) {
        document["evidence"][0]["observations"] = 0;
    });
    rejected([](json& document) {
        document["evidence"][0]["last"]["session"] = 999;
    });
    rejected([](json& document) {
        document["evidence"][0]["first"]["direction"] = "client_to_server";
    });
    rejected([](json& document) {
        document["evidence"][0]["first"]["timestamp_unix_us"] = true;
    });
    rejected([](json& document) {
        document["evidence"][0]["last"]["timestamp_unix_us"] = 999;
    });
    rejected([](json& document) {
        document["evidence"][0]["original"]["packet_id"] = 1;
    });
    rejected([](json& document) {
        document["evidence"][0]["original"]["payload_hex"] = "ff";
    });
    rejected([](json& document) {
        document["evidence"][0]["original"]["payload_hex"] = "a";
    });
    rejected([](json& document) {
        document["evidence"][0]["original"]["payload_hex"] = "gg";
    });
    rejected([](json& document) {
        document["collector_totals"]["payload_bytes"] = 0;
    });
    rejected([](json& document) {
        document["collector_totals"]["payload_bytes"] = 1024 * 1024 + 1;
    });
    rejected([](json& document) {
        document["evidence"].push_back(document["evidence"][0]);
    });
    rejected([](json& document) {
        document["report"]["findings"][0]["confidence"] = "high";
    });
    rejected([](json& document) {
        document["report"]["findings"].clear();
    });
    rejected([](json& document) {
        while (document["evidence"].size() <= 128) {
            document["evidence"].push_back(document["evidence"][0]);
        }
    });

    require(!decode_fingerprint_archive("{") && !decode_fingerprint_archive(string(4 * 1024 * 1024 + 1, ' ')), "Broken and oversized JSON must fail with a bounded reader.");
    require(!decode_fingerprint_archive(string(17, '[') + "0" + string(17, ']')), "Deep JSON must fail before recursive decoding.");

    auto duplicate = original.dump();
    duplicate.insert(1, "\"schema_version\":1,");

    require(!decode_fingerprint_archive(duplicate), "Duplicate schema fields must not be interpreted using last-wins semantics.");
    require(!decode_fingerprint_archive(original.dump() + '\0' + "trailing bytes"), "A null byte must not hide trailing fingerprint data.");
}

void test_comparison_semantics() {
    auto before = archive("Paper", 1);
    auto after = archive("Paper", 900);

    for (auto& entry : after.snapshot.entries) {
        entry.id += 1000;
        entry.observations = 5;
        entry.first.timestamp_unix_us += 10;
        entry.last.timestamp_unix_us += 20;
    }

    const auto same = compare_fingerprint_archives(before, after);

    require(same && std::ranges::all_of(same->changes, [](const auto& row) {
                return row.change == FingerprintChangeKind::Unchanged;
            }),
            "Different local session IDs, evidence IDs, times and counts must not manufacture semantic differences.");

    const auto changed = compare_fingerprint_archives(before, archive("Purpur", 2));

    require(changed && find_change(*changed, FingerprintFindingKind::Inferred, "software.family")->change == FingerprintChangeKind::Changed, "Different software hints must be reported with before/after evidence.");
    const auto description = describe_fingerprint_comparison(*changed);
    require(
        description.contains("applies only to this sample") &&
        description.contains("Evidence IDs are local") &&
        description.find("Evidence IDs are local") == description.rfind("Evidence IDs are local") &&
        description.contains("Server brand: Paper") &&
        description.contains("Server brand: Purpur") &&
        !description.contains("confidence") &&
        !description.contains("Signature catalog") &&
        !description.contains("uninstalled"),
        "Comparison must keep the actual observations on each side and distinguish missing evidence from removal."
    );

    FingerprintCollector conflict_collector;
    brand(conflict_collector, 3, "Paper");
    brand(conflict_collector, 3, "Purpur", ProtocolState::Play, 30);
    const auto conflicting = *make_fingerprint_archive(conflict_collector.snapshot(), 3, before.target);
    const auto result = compare_fingerprint_archives(before, conflicting);

    require(result && find_change(*result, FingerprintFindingKind::Conflict, "software.family")->change == FingerprintChangeKind::Added, "New within-session conflicts must remain explicit comparison findings.");
    require(find_change(*result, FingerprintFindingKind::Observed, "custom_payload.channel")->change == FingerprintChangeKind::Changed, "Channel sets must compare all observed alternatives.");
    require(find_change(*result, FingerprintFindingKind::Advertised, "status.version.name")->change == FingerprintChangeKind::NotObserved, "A missing Status sample must be classified as not observed.");

    auto other_target = before;
    other_target.target = "different:25565";

    require(describe_fingerprint_comparison(*compare_fingerprint_archives(before, other_target)).contains("Targets differ"), "Target changes must remain explicit rather than implying one server changed.");

    auto multiple = before;
    multiple.session = 0;
    const auto more = archive("Fabric", 7);

    for (auto entry : more.snapshot.entries) {
        entry.id += 100;
        multiple.snapshot.entries.push_back(entry);
    }

    multiple.snapshot.stats.evidence += more.snapshot.stats.evidence;
    multiple.snapshot.stats.payload_bytes += more.snapshot.stats.payload_bytes;

    require(!compare_fingerprint_archives(multiple, before), "Several sessions must not be silently pooled into a synthetic fingerprint.");
    require(compare_fingerprint_archives(multiple, before, 7, 1).has_value(), "Explicit session selection must allow comparisons across different recordings.");
    require(!compare_fingerprint_archives(before, after, 999, 900), "Unavailable session selections must fail.");
}

void test_files_and_offline_commands() {
    ArchiveDirectoryFixture temporary;
    const auto file = temporary.directory / "before sample.json";
    const auto after = temporary.directory / "after.json";
    const auto original = archive();

    require(save_fingerprint_archive(file, original).has_value() && load_fingerprint_archive(file).has_value(), "A saved archive must be loadable independently of live sessions.");
    require(!save_fingerprint_archive(file, archive("Purpur")), "Export must preserve existing files.");
    require(*encode_fingerprint_archive(*load_fingerprint_archive(file)) == *encode_fingerprint_archive(original), "Failed overwrite must not change the saved baseline.");
    require(!load_fingerprint_archive(temporary.directory) && !load_fingerprint_archive(temporary.directory / "missing"), "Directories and missing inputs must fail without waiting for stream data.");
    require(save_fingerprint_archive(after, archive("Purpur", 2)).has_value(), "The second file must be independently saved.");

    ostringstream output, errors;
    vector<string> storage{file.string(), "--evidence", "1"};
    vector<string_view> arguments;

    for (const auto& value : storage) {
        arguments.push_back(value);
    }

    require(
        m1tmc::run_fingerprint_inspection(arguments, output, errors) == 0 &&
        output.str().contains("original status") &&
        errors.str().empty(),
        "Offline inspection must retrieve original samples without connecting to a server."
    );

    output.str("");
    storage = {file.string(), after.string()};
    arguments = {storage[0], storage[1]};

    require(
        m1tmc::run_fingerprint_comparison(arguments, output, errors) == 0 &&
        output.str().contains("changed") &&
        output.str().contains("Purpur"),
        "Offline comparison must succeed when findings differ."
    );

    arguments = {storage[0], storage[1], "--after-session", "999"};

    require(m1tmc::run_fingerprint_comparison(arguments, output, errors) == 1, "Offline invalid selections must produce a nonzero exit code.");

    arguments = {storage[0], "--session", "1", "--session", "1"};

    require(m1tmc::run_fingerprint_inspection(arguments, output, errors) == 1, "Duplicate offline selectors must be rejected.");

    auto unsafe = original;
    unsafe.target = "server\x1b[31m";
    const auto escaped_file = temporary.directory / "escaped.json";

    require(save_fingerprint_archive(escaped_file, unsafe).has_value(), "Metadata may retain controls as escaped JSON data.");

    const auto escaped_path = escaped_file.string();
    arguments = {escaped_path};
    output.str("");

    require(m1tmc::run_fingerprint_inspection(arguments, output, errors) == 0 && !output.str().contains('\x1b'), "Offline display must escape target metadata rather than executing terminal controls.");
}

}

int main() {
    try {
        test_reported_player_counts();
        test_round_trip_and_originals();
        test_rejected_files();
        test_comparison_semantics();
        test_files_and_offline_commands();
        std::cout << "Fingerprint archive tests passed.\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
