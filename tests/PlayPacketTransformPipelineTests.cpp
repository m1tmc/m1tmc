#include "codec/MinecraftCompression.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformPipeline.hpp"
#include "protocol/play/PlayPacketTransformApplier.hpp"

#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::apply_play_packet_transform;
using m1tmc::decode_compressed_packet;
using m1tmc::Difficulty;
using m1tmc::encode_minecraft_packet;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformConfig;
using m1tmc::PlayPacketTransformError;
using m1tmc::PlayPacketTransformFunction;
using m1tmc::PlayPacketTransformResult;
using m1tmc::PlayPacketTransformRule;
using m1tmc::ProtocolState;
using m1tmc::run_play_packet_transform_pipeline;
using m1tmc::transform_play_packet;
using std::array;
using std::byte;
using std::expected;
using std::move;
using std::nullopt;
using std::runtime_error;
using std::string;
using std::unexpected;
using std::vector;

using RuleResult = expected<PlayPacketTransformResult, PlayPacketTransformError>;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
const MinecraftPacket ORIGINAL{0x7FFF, {byte{1}}};
int calls = 0;

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

RuleResult pass_rule(const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) {
    ++calls;
    return PlayPacketTransformResult::pass();
}

RuleResult replace_rule(const MinecraftPacket& packet, const PacketContext& context, const PlayPacketTransformConfig& config) {
    ++calls;
    require(packet.identifier == ORIGINAL.identifier && packet.payload == ORIGINAL.payload, "First rule should receive the original packet.");
    require(context.protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 && context.state == ProtocolState::Play && context.direction == PacketDirection::ServerToClient, "Rules must receive the packet context.");
    require(config.forced_difficulty == Difficulty::Hard && config.forced_held_item_slot == 0, "Rules must receive the configuration.");
    return PlayPacketTransformResult::modify(MinecraftPacket{0x7FFE, {byte{2}}});
}

RuleResult append_rule(const MinecraftPacket& packet, const PacketContext&, const PlayPacketTransformConfig&) {
    ++calls;
    require(packet.identifier == 0x7FFE && packet.payload == vector<byte>{byte{2}}, "Later rules must see the replacement, even across Pass rules.");
    auto replacement = packet;
    replacement.payload.push_back(byte{3});
    return PlayPacketTransformResult::modify(move(replacement));
}

RuleResult drop_rule(const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) {
    ++calls;
    return PlayPacketTransformResult::drop();
}

RuleResult fail_rule(const MinecraftPacket& packet, const PacketContext&, const PlayPacketTransformConfig&) {
    ++calls;
    require(packet.identifier == 0x7FFE, "A failing rule must receive the preceding replacement.");
    return unexpected(PlayPacketTransformError::PacketDecodingFailed);
}

void test_empty_and_pass_only_pipelines() {
    const auto empty = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {}, {});
    require(empty && empty->action == PlayPacketTransformAction::Pass && !empty->packet && empty->applied_rules.empty(), "Empty pipeline must pass without a replacement or metadata.");
    const array rules{PlayPacketTransformRule{"first", pass_rule}, PlayPacketTransformRule{"second", pass_rule}};
    calls = 0;
    const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {}, rules);
    require(result && result->action == PlayPacketTransformAction::Pass && !result->packet && result->applied_rules.empty(), "Pass-only pipeline must retain original forwarding semantics.");
    require(calls == 2, "Pass must continue to subsequent rules.");
}

void test_ordered_composition_and_metadata_ownership() {
    string first_name = "replace";
    const array rules{PlayPacketTransformRule{first_name, replace_rule}, PlayPacketTransformRule{"pass", pass_rule}, PlayPacketTransformRule{"append", append_rule}};
    calls = 0;
    const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {Difficulty::Hard, 0}, rules);
    first_name.assign("changed");
    require(result && result->action == PlayPacketTransformAction::Modify && result->packet, "Composed modifications must yield a replacement.");
    require(calls == 3, "Rules must execute once in registration order.");
    require(result->packet->identifier == 0x7FFE && result->packet->payload == vector<byte>{byte{2}, byte{3}}, "Pipeline must retain the last replacement.");
    require(ORIGINAL.identifier == 0x7FFF && ORIGINAL.payload == vector<byte>{byte{1}}, "Pipeline must not mutate the caller's original packet.");
    require(result->applied_rules.size() == 2, "Only Modify and Drop actions should be recorded.");
    require(result->applied_rules[0].rule_name == "replace" && result->applied_rules[1].rule_name == "append", "Metadata must own rule names and preserve action order.");
    require(result->applied_rules[0].action == PlayPacketTransformAction::Modify && result->applied_rules[1].action == PlayPacketTransformAction::Modify, "Each record must identify its action.");
    const array trailing_pass{PlayPacketTransformRule{"replace", replace_rule}, PlayPacketTransformRule{"pass", pass_rule}};
    const auto retained = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {Difficulty::Hard, 0}, trailing_pass);
    require(retained && retained->action == PlayPacketTransformAction::Modify && retained->packet->payload == vector<byte>{byte{2}}, "A final Pass must not discard a preceding modification.");
}

void test_drop_is_terminal() {
    const array rules{PlayPacketTransformRule{"replace", replace_rule}, PlayPacketTransformRule{"drop", drop_rule}, PlayPacketTransformRule{"unreachable", pass_rule}};
    calls = 0;
    const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {Difficulty::Hard, 0}, rules);
    require(result && result->action == PlayPacketTransformAction::Drop && !result->packet, "Drop must discard any preceding replacement.");
    require(calls == 2, "No rule may execute after Drop.");
    require(result->applied_rules.size() == 2 && result->applied_rules[1].rule_name == "drop" && result->applied_rules[1].action == PlayPacketTransformAction::Drop, "Drop must retain ordered local provenance.");
    const auto wire = encode_minecraft_packet(ORIGINAL);
    require(wire.has_value(), "Fixture should encode.");
    const auto applied = apply_play_packet_transform(*wire, *result, nullopt);
    require(applied && !applied->has_value(), "A dropped result must emit no packet, regardless of metadata.");
}

void test_error_is_terminal() {
    const array rules{PlayPacketTransformRule{"replace", replace_rule}, PlayPacketTransformRule{"fail", fail_rule}, PlayPacketTransformRule{"unreachable", pass_rule}};
    calls = 0;
    const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {Difficulty::Hard, 0}, rules);
    require(!result && result.error() == PlayPacketTransformError::PacketDecodingFailed, "Error must propagate without exposing a partial replacement.");
    require(calls == 2, "No rule may execute after an error.");
}

void test_invalid_rule_definitions() {
    for (const auto invalid : {PlayPacketTransformRule{"", pass_rule}, PlayPacketTransformRule{"missing", nullptr}}) {
        const array rules{PlayPacketTransformRule{"first", pass_rule}, invalid};
        calls = 0;
        const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {}, rules);
        require(!result && result.error() == PlayPacketTransformError::InvalidRuleDefinition, "Empty names and null functions must be rejected.");
        require(calls == 0, "All definitions must be checked before executing any rule.");
    }
}

void test_invalid_rule_results() {
    const array<PlayPacketTransformFunction, 6> invalid_functions{
        [](const MinecraftPacket& packet, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult{PlayPacketTransformAction::Pass, packet}; },
        [](const MinecraftPacket& packet, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult{PlayPacketTransformAction::Drop, packet}; },
        [](const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult{PlayPacketTransformAction::Modify, nullopt}; },
        [](const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult{static_cast<PlayPacketTransformAction>(99), nullopt}; },
        [](const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult::modify(MinecraftPacket{-1, {}}); },
        [](const MinecraftPacket&, const PacketContext&, const PlayPacketTransformConfig&) -> RuleResult { return PlayPacketTransformResult{PlayPacketTransformAction::Pass, nullopt, {{"forged", PlayPacketTransformAction::Modify}}}; }
    };
    for (const auto function : invalid_functions) {
        const array rules{PlayPacketTransformRule{"invalid", function}, PlayPacketTransformRule{"unreachable", pass_rule}};
        calls = 0;
        const auto result = run_play_packet_transform_pipeline(ORIGINAL, CLIENTBOUND, {}, rules);
        require(!result && result.error() == PlayPacketTransformError::InvalidRuleResult, "Malformed results must be rejected before forwarding.");
        require(calls == 0, "Malformed results must stop the pipeline.");
    }
}

void test_builtin_rule_metadata_and_wire_output() {
    const PlayPacketTransformConfig config{Difficulty::Hard, 0};
    const MinecraftPacket difficulty{0x0A, {byte{1}, byte{1}}};
    const auto transformed = transform_play_packet(difficulty, CLIENTBOUND, config);
    require(transformed && transformed->action == PlayPacketTransformAction::Modify, "Configured Difficulty rule should modify.");
    require(transformed->applied_rules.size() == 1 && transformed->applied_rules[0].rule_name == "force_difficulty", "Difficulty modification must name the responsible rule.");
    const auto original_wire = encode_minecraft_packet(difficulty);
    require(original_wire.has_value(), "Fixture should encode.");
    const auto applied = apply_play_packet_transform(*original_wire, *transformed, 1);
    require(applied && applied->has_value(), "Modified packet should be compressed successfully.");
    const auto decoded = decode_compressed_packet(**applied, 1);
    require(decoded && *decoded == vector<byte>{byte{0x0A}, byte{3}, byte{1}}, "Wire data must contain only the Minecraft packet, with no rule metadata.");
    const auto slot = transform_play_packet(MinecraftPacket{0x34, {byte{0}, byte{5}}}, SERVERBOUND, config);
    require(slot && slot->packet && slot->packet->payload == vector<byte>{byte{0}, byte{0}}, "Slot policy must preserve M6 behaviour.");
    require(slot->applied_rules.size() == 1 && slot->applied_rules[0].rule_name == "force_held_slot", "Slot modification must name the responsible rule.");
    const auto matching = transform_play_packet(MinecraftPacket{0x34, {byte{0}, byte{0}}}, SERVERBOUND, config);
    require(matching && matching->action == PlayPacketTransformAction::Pass && matching->applied_rules.empty(), "Already-matching slot zero must pass without modification metadata.");
    const auto disabled = transform_play_packet(difficulty, CLIENTBOUND, {});
    require(disabled && disabled->action == PlayPacketTransformAction::Pass && disabled->applied_rules.empty(), "Disabled policies must be transparent.");
    const auto unknown = transform_play_packet(ORIGINAL, CLIENTBOUND, config);
    require(unknown && unknown->action == PlayPacketTransformAction::Pass && unknown->applied_rules.empty(), "Unknown packets must pass with no misleading rule metadata.");
}

}

int main() {
    test_empty_and_pass_only_pipelines();
    test_ordered_composition_and_metadata_ownership();
    test_drop_is_terminal();
    test_error_is_terminal();
    test_invalid_rule_definitions();
    test_invalid_rule_results();
    test_builtin_rule_metadata_and_wire_output();
}
