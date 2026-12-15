// SPDX-License-Identifier: MPL-2.0

#include "CaptureEntityTestSupport.hpp"
#include "TestSupport.hpp"
#include "WorldFixtureSupport.hpp"
#include "research/WorldTracker.hpp"
#include "capture/CaptureEntities.hpp"
#include "capture/PlayPacketCaptureSerializer.hpp"

#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

using m1tmc::CaptureIndex;
using m1tmc::CapturePayloadMode;
using m1tmc::EntityState;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::reconstruct_capture_entities;
using m1tmc::serialize_play_packet_event_json;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::capture_entities::health;
using m1tmc::test::capture_entities::line;
using m1tmc::test::capture_entities::packet;
using m1tmc::test::capture_entities::spawn;
using nlohmann::json;
using std::byte;
using std::string;
using std::uint64_t;
using std::vector;
using std::filesystem::path;

struct CaptureFileFixture {
    path file;

    CaptureFileFixture() {
        file = m1tmc::test::temporary_directory("m1t-capture-") / "capture.jsonl";
    }

    ~CaptureFileFixture() {
        std::filesystem::remove_all(file.parent_path());
    }
};

void write(const path& file, const string& data) {
    std::ofstream output(file, std::ios::binary);
    output << data;

    require(output.good(), "Capture fixtures must be written completely.");
}

void check_prefix_and_original_policy() {
    CaptureFileFixture directory;
    auto injected = spawn(3, 666, 9);
    injected.injected = true;

    auto delivered = health(4, 0);
    delivered.delivery = PlayPacketDelivery{3, true, {}};

    auto receipt = json::parse(serialize_play_packet_event_json(delivered));
    receipt["replacement"] = json::object();

    auto changed = json::parse(serialize_play_packet_event_json(health(5, 5)));
    changed["transform"]["action"] = "modify";
    changed["result"] = {{"id", 0}, {"payload_size", 0}, {"payload_hex", ""}};

    auto removed = json::parse(serialize_play_packet_event_json(packet(6, "entity_destroy", {byte{1}, byte{42}})));
    removed["transform"]["action"] = "drop";
    removed["result"] = nullptr;

    const auto bytes = line(spawn(1, 1)) + line(spawn(1, 999, 2, "b")) + line(health(2, 17.5F)) + line(injected) + receipt.dump() + '\n' + changed.dump() + '\n' +
                       removed.dump() + '\n' + line(spawn(7, 7, 3));

    write(directory.file, bytes);
    CaptureIndex index(directory.file);

    require(index.open().has_value(), "A complete multi-session capture must index.");

    const auto first = reconstruct_capture_entities(index, 0);
    const auto other = reconstruct_capture_entities(index, 1);
    const auto observed = reconstruct_capture_entities(index, 2);

    require(
        first &&
        first->tracker.snapshot().entries.size() == 1 &&
        !first->tracker.snapshot().entries.front().observations.contains("Health"),
        "An early capture point must not contain health observed later."
    );
    require(
        other &&
        other->session_id == "b" &&
        other->tracker.snapshot().entries.front().position->x == 999,
        "Interleaved session IDs must reconstruct independently."
    );
    require(
        observed &&
        observed->tracker.snapshot().entries.front().observations.at("Health").value == "17.5" &&
        observed->tracker.history(42).entries.front().sequence == 2,
        "History and values must stop at the selected source row."
    );

    const auto later = reconstruct_capture_entities(index, 5);
    const auto closed = reconstruct_capture_entities(index, 6);
    const auto reused = reconstruct_capture_entities(index, 7);
    const auto backward = reconstruct_capture_entities(index, 0);

    require(
        later &&
        later->gaps == 0 &&
        later->ignored == 2 &&
        later->tracker.snapshot().entries.front().observations.at("Health").value == "5",
        "Injected packets and write notifications must not alter the tracker; original bytes must take precedence over transformed results."
    );
    require(
        closed &&
        closed->tracker.snapshot().entries.empty() &&
        closed->tracker.snapshot({}, true).entries.front().state == EntityState::Removed,
        "A dropped destroy still belongs to the original observed history and must close that observed lifetime."
    );
    require(
        reused &&
        reused->tracker.snapshot().entries.front().generation == 2 &&
        !reused->tracker.snapshot().entries.front().observations.contains("Health"),
        "A later reused numeric ID must start a distinct lifetime without inherited values."
    );
    require(
        backward &&
        backward->tracker.snapshot().entries.front().generation == 1 &&
        !backward->tracker.snapshot().entries.front().observations.contains("Health"),
        "Seeking backwards must discard future reconstructed lifetimes and observations."
    );
    require(index.load(0).has_value() && index.load(7).has_value(), "Background reconstruction must use an independent reader rather than sharing the inspector's stream.");
}

void check_gaps_and_payload_limits() {
    CaptureFileFixture directory;

    write(directory.file,
        line(spawn(1, 1)) + line(health(2, 17.5F)) + line(packet(3, "entity_destroy", {byte{1}, byte{42}}), CapturePayloadMode::Metadata) +
            line(spawn(4, 4, 4)));
    CaptureIndex metadata(directory.file);

    require(metadata.open().has_value(), "Metadata records must remain valid indexed evidence.");

    const auto gap = reconstruct_capture_entities(metadata, 2);
    const auto after = reconstruct_capture_entities(metadata, 3);

    require(
        gap &&
        gap->metadata == 1 &&
        gap->gaps == 1 &&
        gap->tracker.snapshot().entries.empty(),
        "Missing original payloads must close uncertain lifetimes instead of treating missing bytes as valid packets."
    );

    const auto closed = gap->tracker.snapshot({}, true).entries.front();

    require(
        closed.state == EntityState::EvidenceGap &&
        closed.observations.at("Health").stale &&
        !closed.position_issue.empty(),
        "Pre-gap evidence must remain explicitly stale and unavailable for current position or distance."
    );
    require(
        after &&
        after->tracker.snapshot().entries.front().generation == 2 &&
        !after->tracker.snapshot().entries.front().observations.contains("Health"),
        "A post-gap spawn must not inherit a stale prior identity or health."
    );

    write(directory.file, line(spawn(1, 1)) + "invalid record\n" + line(spawn(1, 999, 2, "b")) + line(health(3, 17.5F)));
    CaptureIndex invalid(directory.file);

    require(invalid.open().has_value(), "Malformed lines must leave indexed valid rows available.");

    const auto missing = reconstruct_capture_entities(invalid, 2);

    require(
        missing &&
        missing->invalid_lines == 1 &&
        missing->missing_sequences == 1 &&
        missing->tracker.snapshot().entries.front().generation == 2 &&
        !missing->tracker.snapshot().entries.front().uuid &&
        !missing->tracker.snapshot().entries.front().position,
        "Unknown-session malformed lines and sequence gaps must prevent identity and coordinate inheritance across missing evidence."
    );

    auto dropped = health(4, 8);
    dropped.dropped_events_before = 1;
    write(directory.file, line(spawn(1, 1)) + line(dropped));
    CaptureIndex losses(directory.file);

    require(losses.open().has_value(), "Dropped-event fixtures must index.");

    const auto loss = reconstruct_capture_entities(losses, 1);

    require(
        loss &&
        loss->drop_records == 1 &&
        loss->gaps == 1 &&
        loss->tracker.snapshot().entries.front().generation == 2,
        "Reported dropped events must invalidate earlier lifetime assumptions."
    );

    write(directory.file, line(spawn(1, 1)) + line(packet(2, "entity_metadata", vector<byte>(65537, byte{0}))));
    CaptureIndex large(directory.file);

    require(large.open().has_value(), "Oversized payloads may still be valid capture records.");

    const auto oversized = reconstruct_capture_entities(large, 1);

    require(
        oversized &&
        oversized->oversized == 1 &&
        oversized->tracker.snapshot().entries.empty(),
        "Payloads above the tracker limit must become evidence gaps without oversized retained packet copies."
    );
}

void check_cancellation_mutation_and_order() {
    CaptureFileFixture directory;

    write(directory.file, line(spawn(1, 1)) + line(health(2, 8)));
    CaptureIndex index(directory.file);

    require(index.open().has_value(), "Reconstruction validation needs an indexed fixture.");

    std::stop_source stopped;
    stopped.request_stop();

    require(
        !reconstruct_capture_entities(index, 0, stopped.get_token()) &&
        !reconstruct_capture_entities(index, 99) &&
        !reconstruct_capture_entities(index, 1, {}, 1),
        "Cancellation, invalid points and byte-budget exhaustion must return no misleading partial result."
    );

    write(directory.file, line(spawn(1, 9)) + line(health(2, 8)));

    require(!reconstruct_capture_entities(index, 1), "Changing an earlier indexed record must fail fingerprint validation even when the selected row itself did not change.");

    for (const auto& bad : {line(spawn(1, 1)) + line(health(1, 8)), line(spawn(2, 1)) + line(health(1, 8))}) {
        write(directory.file, bad);
        CaptureIndex unordered(directory.file);

        require(unordered.open().has_value() && !reconstruct_capture_entities(unordered, 1), "Duplicate or reversed session sequence numbers must not produce an invented chronological state.");
    }
}

void check_recorded_terrain() {
    using namespace m1tmc::test::world;
    CaptureFileFixture directory;
    for (const auto& definition : m1tmc::supported_protocols()) {
        const auto protocol = definition.version;
        const auto source = fixture(protocol);
        string data;
        uint64_t sequence = 0;

        const auto append = [&](PlayPacketEvent packet) {
            packet.sequence = ++sequence;
            data += line(packet);
        };

        if (!definition.chunks->numeric_dimension && !definition.chunks->login_registry) {
            if (source.contains("biomes")) {
                append(registry(protocol, payload(source, "biomes")));
            }
            append(registry(protocol, payload(source, "registry")));
        }

        append(event(protocol, "login", 0, payload(source, "login")));
        append(event(protocol, "map_chunk", 0, payload(source, "chunk")));
        const auto row = sequence - 1;
        append(event(protocol, "respawn", 0, payload(source, "respawn_nether")));
        write(directory.file, data);

        CaptureIndex index(directory.file);
        require(index.open().has_value(), "Recorded world packets must index.");
        const auto replay = reconstruct_capture_entities(index, row);
        const auto label = "Protocol " + std::to_string(protocol);
        require(replay && !replay->gaps && replay->terrain && replay->terrain->retained_chunks == 1, label + " must reconstruct a complete recorded column without an entity gap.");
        const auto& terrain = *replay->terrain;
        const auto* chunk = terrain.chunk(-3, 5);
        require(chunk && chunk->mesh && !terrain.pending_meshes, label + " must supply renderable recorded terrain.");

        for (const auto& sample : source.at("samples")) {
            const auto state = terrain.block(-48 + sample[0].get<int>(), sample[1].get<int>(), 80 + sample[2].get<int>());
            require(state == sample[3].get<int>(), label + " must preserve exact recorded states at negative coordinates.");
        }

        const auto moved = reconstruct_capture_entities(index, row + 1);
        require(moved && moved->terrain && moved->terrain->chunks.empty() && terrain.retained_chunks == 1, label + " must isolate earlier recorded terrain from a later dimension.");
    }
}

void check_recorded_latency() {
    CaptureFileFixture directory;
    vector<byte> payload{byte{16}, byte{1}};
    payload.insert(payload.end(), 15, byte{0});
    payload.push_back(byte{1});
    payload.push_back(byte{81});
    write(directory.file, line(spawn(1, 1)) + line(packet(2, "player_info", payload)));
    CaptureIndex index(directory.file);

    require(index.open().has_value(), "Recorded latency evidence must index as ordinary capture data.");

    const auto before = reconstruct_capture_entities(index, 0);
    const auto reported = reconstruct_capture_entities(index, 1);

    require(before && !before->tracker.snapshot().entries.front().player_latency, "Earlier capture positions must not acquire later reports.");
    require(
        reported &&
        reported->tracker.snapshot().entries.front().player_latency &&
        reported->tracker.snapshot().entries.front().player_latency->milliseconds == 81 &&
        reported->tracker.snapshot().entries.front().player_latency->sequence == 2,
        "Reconstructed original packets must retain server-reported latency with its actual source sequence."
    );
}

}

int main() {
    check_prefix_and_original_policy();
    check_gaps_and_payload_limits();
    check_cancellation_mutation_and_order();
    check_recorded_terrain();
    check_recorded_latency();
    std::cout << "Capture entity tests passed.\n";
}
