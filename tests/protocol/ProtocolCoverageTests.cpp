// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <cstddef>
#include <cstdint>
#include <set>
#include <sstream>
#include <utility>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::audit_play_schema;
using m1tmc::decode_packet_structure;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::run_protocol_coverage;
using m1tmc::SchemaCoverage;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::int32_t;
using std::ostringstream;
using std::pair;
using std::set;
using std::string;
using std::string_view;
using std::vector;

void test_registry_coverage() {
    const auto rows = audit_play_schema(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8);
    const auto packet_count = m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES.size() + m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES.size();

    require(rows.size() == packet_count, "Every registered direction/ID must be audited.");

    set<pair<PacketDirection, int32_t>> keys;
    bool saw_held_item_slot = false;
    bool saw_opaque_payload = false;
    bool saw_nbt = false;
    bool saw_runtime_condition = false;

    for (const auto& row : rows) {
        require(keys.emplace(row.direction, row.identifier).second, "Coverage identities must be unique.");
        require(row.status != SchemaCoverage::Missing, "Bundled packet names must resolve to schemas.");

        if (row.direction == PacketDirection::ClientToServer && row.name == "held_item_slot") {
            saw_held_item_slot = true;

            require(row.status == SchemaCoverage::Supported && row.reasons.empty(), "Simple slot fields must have no schema blockers.");

            const PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, row.direction};

            const auto decoded = decode_packet_structure({row.identifier, {byte{0}, byte{5}}}, context);

            require(decoded.status == StructuredDecodeStatus::Complete, "Representative supported fixture must decode completely.");
        }

        if (row.name == "custom_payload") {
            saw_opaque_payload = true;

            require(row.status == SchemaCoverage::Gaps, "Opaque channel content must not be advertised as fully understood.");
        }

        if (row.name == "kick_disconnect") {
            saw_nbt = true;

            require(row.status == SchemaCoverage::Supported, "NBT-only packets must have no static type blockers.");
        }

        if (row.name == "profileless_chat") {
            require(row.status == SchemaCoverage::Conditional, "Registry-backed chat types must report their runtime branch, not an unsupported primitive.");
        }

        if (row.status == SchemaCoverage::Conditional) {
            saw_runtime_condition = true;
        }

        for (const string& reason : row.reasons) {
            require(reason != "unsupported type: anonymousNbt" && reason != "unsupported type: anonOptionalNbt", "NBT must no longer be reported as unsupported.");
        }
    }

    require(
        saw_held_item_slot &&
        saw_opaque_payload &&
        saw_nbt &&
        saw_runtime_condition,
        "Audit must cover primitives, opaque payloads, NBT layouts and runtime conditions."
    );

    for (const auto protocol : {773, 774, 775, 776, 777}) {
        for (const auto& row : audit_play_schema(protocol)) {
            if (row.direction == PacketDirection::ServerToClient && (row.name == "spawn_entity" || row.name == "entity_velocity" || row.name == "rel_entity_move" || row.name == "entity_move_look")) {
                require(row.status == SchemaCoverage::Supported, "Verified packed velocity and delta envelopes must permit complete entity packet inspection.");
            }
        }
    }
}

void test_cli() {
    ostringstream output;
    ostringstream errors;
    const vector<string_view> arguments{"--protocol", "772", "--direction", "c2s", "--name", "held_item_slot"};

    require(run_protocol_coverage(arguments, output, errors) == 0 && errors.str().empty(), "Valid filters must succeed.");
    require(
        output.str().contains("c2s 0x34 held_item_slot | supported") &&
        output.str().contains("supported=1 conditional=0 gaps=0 missing=0"),
        "Filters and totals must agree."
    );
    require(
        output.str().contains("It cannot verify packet bytes") &&
        output.str().contains("128 array/NBT collection entries"),
        "Static audit must disclose runtime limits."
    );

    const vector<vector<string_view>> invalid_arguments{{"--protocol", "999999"}, {"--direction", "bad"}, {"--status", "complete"}, {"--name"}};

    for (const auto& invalid : invalid_arguments) {
        require(run_protocol_coverage(invalid, output, errors) == 1, "Invalid CLI arguments must fail.");
    }

    output.str("");
    output.clear();
    const vector<string_view> no_match{"--name", "not_a_packet"};

    require(
        run_protocol_coverage(no_match, output, errors) == 0 &&
        output.str().contains("supported=0 conditional=0 gaps=0 missing=0"),
        "Empty selection must report zero totals."
    );
}

}

int main() {
    test_registry_coverage();
    test_cli();

    return 0;
}
