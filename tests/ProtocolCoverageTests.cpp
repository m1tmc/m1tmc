#include "protocol/ProtocolCoverage.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <set>
#include <sstream>
#include <stdexcept>

namespace {

using m1tmc::PacketDirection;
using m1tmc::SchemaCoverage;
using m1tmc::audit_play_schema;
using m1tmc::run_protocol_coverage;
using std::string;
using std::string_view;
using std::vector;

void require(bool condition, string_view message) {
    if (!condition) throw std::runtime_error(string(message));
}

void test_registry_coverage() {
    const auto rows = audit_play_schema();
    require(rows.size() == m1tmc::v772::SERVERBOUND_PLAY_PACKET_NAMES.size() + m1tmc::v772::CLIENTBOUND_PLAY_PACKET_NAMES.size(), "Every registered direction/ID must be audited.");
    std::set<std::pair<PacketDirection, std::int32_t>> keys;
    bool slot = false, opaque = false, nbt = false, conditional = false;
    for (const auto& row : rows) {
        require(keys.emplace(row.direction, row.identifier).second, "Coverage identities must be unique.");
        require(row.status != SchemaCoverage::Missing, "Bundled packet names must resolve to schemas.");
        if (row.direction == PacketDirection::ClientToServer && row.name == "held_item_slot") {
            slot = true;
            require(row.status == SchemaCoverage::Supported && row.reasons.empty(), "Simple slot fields must have no schema blockers.");
            const auto decoded = m1tmc::decode_packet_structure({row.identifier, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, row.direction});
            require(decoded.status == m1tmc::StructuredDecodeStatus::Complete, "Representative supported fixture must decode completely.");
        }
        if (row.name == "custom_payload") {
            opaque = true;
            require(row.status == SchemaCoverage::Gaps, "Opaque channel content must not be advertised as fully understood.");
        }
        for (const auto& reason : row.reasons) {
            require(reason != "unsupported type: anonymousNbt" && reason != "unsupported type: anonOptionalNbt", "NBT must no longer be reported as unsupported.");
        }
        if (row.name == "kick_disconnect") { nbt = true; require(row.status == SchemaCoverage::Supported, "NBT-only packets must have no static type blockers."); }
        if (row.status == SchemaCoverage::Conditional) conditional = true;
    }
    require(slot && opaque && nbt && conditional, "Audit must cover primitives, opaque payloads, NBT layouts and runtime conditions.");
}

void test_cli() {
    std::ostringstream out, errors;
    const vector<string_view> args{"--direction", "c2s", "--name", "held_item_slot"};
    require(run_protocol_coverage(args, out, errors) == 0 && errors.str().empty(), "Valid filters must succeed.");
    require(out.str().contains("c2s 0x34 held_item_slot | supported") && out.str().contains("supported=1 conditional=0 gaps=0 missing=0"), "Filters and totals must agree.");
    require(out.str().contains("not observed decode results") && out.str().contains("128 array/NBT collection entries"), "Static audit must disclose runtime limits.");
    for (const auto& invalid : vector<vector<string_view>>{{"--protocol", "773"}, {"--direction", "bad"}, {"--status", "complete"}, {"--name"}}) require(run_protocol_coverage(invalid, out, errors) == 1, "Invalid CLI arguments must fail.");
    out.str(""); out.clear();
    require(run_protocol_coverage(vector<string_view>{"--name", "not_a_packet"}, out, errors) == 0 && out.str().contains("supported=0 conditional=0 gaps=0 missing=0"), "Empty selection must report zero totals.");
}

}

int main() {
    test_registry_coverage();
    test_cli();
}
