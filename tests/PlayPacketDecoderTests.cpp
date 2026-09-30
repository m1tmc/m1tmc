#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>
#include <utility>

namespace {

using m1tmc::decode_keep_alive_packet;
using m1tmc::decode_typed_play_packet;
using m1tmc::KeepAlivePacket;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDecodeError;
using m1tmc::decode_difficulty_packet;
using m1tmc::Difficulty;
using m1tmc::DifficultyPacket;
using m1tmc::transform_play_packet;
using m1tmc::decode_held_item_slot_packet;
using m1tmc::HeldItemSlotPacket;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformResult;
using m1tmc::PlayPacketTransformConfig;
using std::byte;
using std::get;
using std::holds_alternative;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void append_signed_64_bit_integer(vector<byte>& payload, std::int64_t value) {
    const std::uint64_t encoded_value = static_cast<std::uint64_t>(value);

    for (int shift = 56; shift >= 0; shift -= 8) {
        payload.push_back(byte{static_cast<unsigned char>((encoded_value >> shift) & 0xFF)});
    }
}

MinecraftPacket make_keep_alive_packet(std::int32_t identifier, std::int64_t keep_alive_identifier) {
    vector<byte> payload;
    append_signed_64_bit_integer(payload, keep_alive_identifier);
    return MinecraftPacket{identifier, std::move(payload)};
}

void test_clientbound_keep_alive() {
    const MinecraftPacket packet = make_keep_alive_packet(0x26, 123456789);
    const auto result = decode_keep_alive_packet(packet, PacketDirection::ServerToClient);

    require(result.has_value(), "Valid clientbound Keep Alive should decode.");
    require(result->identifier == 123456789, "Clientbound Keep Alive identifier should decode correctly.");
}

void test_serverbound_keep_alive() {
    const MinecraftPacket packet = make_keep_alive_packet(0x1B, -123456789);
    const auto result = decode_keep_alive_packet(packet, PacketDirection::ClientToServer);

    require(result.has_value(), "Valid serverbound Keep Alive should decode.");
    require(result->identifier == -123456789, "Serverbound Keep Alive identifier should decode correctly.");
}

void test_keep_alive_rejects_wrong_direction() {
    const MinecraftPacket packet = make_keep_alive_packet(0x26, 123);
    const auto result = decode_keep_alive_packet(packet, PacketDirection::ClientToServer);

    require(!result.has_value(), "Keep Alive with the wrong directional packet identifier should be rejected.");
    require(result.error() == PlayPacketDecodeError::UnexpectedPacketIdentifier, "Wrong-direction Keep Alive should report UnexpectedPacketIdentifier.");
}

void test_keep_alive_rejects_trailing_data() {
    MinecraftPacket packet = make_keep_alive_packet(0x26, 123);
    packet.payload.push_back(byte{0x00});

    const auto result = decode_keep_alive_packet(packet, PacketDirection::ServerToClient);

    require(!result.has_value(), "Keep Alive with trailing data should be rejected.");
    require(result.error() == PlayPacketDecodeError::TrailingPacketData, "Trailing Keep Alive data should report TrailingPacketData.");
}

void test_typed_decoder_recognizes_keep_alive() {
    const MinecraftPacket packet = make_keep_alive_packet(0x26, 456);
    const auto result = decode_typed_play_packet(packet, PacketDirection::ServerToClient);

    require(result.has_value(), "Typed Play decoding should succeed for a valid Keep Alive.");
    require(result->has_value(), "Keep Alive should produce a typed packet.");
    require(holds_alternative<KeepAlivePacket>(**result), "Typed packet should contain KeepAlivePacket.");
    require(get<KeepAlivePacket>(**result).identifier == 456, "Typed Keep Alive identifier should be preserved.");
}

void test_typed_decoder_ignores_unhandled_packet() {
    const MinecraftPacket packet{0x2B, {}};
    const auto result = decode_typed_play_packet(packet, PacketDirection::ServerToClient);

    require(result.has_value(), "Unhandled Play packet should not be a decoding error.");
    require(!result->has_value(), "Unhandled Play packet should not produce a typed packet.");
}

void test_typed_decoder_ignores_keep_alive_identifier_in_wrong_direction() {
    const MinecraftPacket packet = make_keep_alive_packet(0x26, 123);
    const auto result = decode_typed_play_packet(packet, PacketDirection::ClientToServer);

    require(result.has_value(), "Packet that is not typed in this direction should not fail decoding.");
    require(!result->has_value(), "Packet identifier should only be treated as Keep Alive in its correct direction.");
}

void test_typed_decoder_rejects_malformed_keep_alive() {
    const MinecraftPacket packet{0x26, {byte{0x00}}};
    const auto result = decode_typed_play_packet(packet, PacketDirection::ServerToClient);

    require(!result.has_value(), "Malformed recognized typed packet should fail decoding.");
    require(result.error() == PlayPacketDecodeError::InvalidPacketData, "Malformed Keep Alive should report InvalidPacketData.");
}

void test_clientbound_difficulty() {
    const MinecraftPacket packet{0x0A, {byte{0x02}, byte{0x01}}};
    const auto result = decode_difficulty_packet(packet, PacketDirection::ServerToClient);

    require(result.has_value(), "Valid Difficulty packet should decode.");
    require(result->difficulty == Difficulty::Normal, "Difficulty should decode as Normal.");
    require(result->locked, "Difficulty lock flag should decode.");
}

void test_typed_decoder_recognizes_difficulty() {
    const MinecraftPacket packet{0x0A, {byte{0x03}, byte{0x00}}};
    const auto result = decode_typed_play_packet(packet, PacketDirection::ServerToClient);

    require(result.has_value(), "Typed Difficulty decoding should succeed.");
    require(result->has_value(), "Difficulty should produce a typed packet.");
    require(holds_alternative<DifficultyPacket>(**result), "Typed packet should contain DifficultyPacket.");

    const auto& difficulty = get<DifficultyPacket>(**result);

    require(difficulty.difficulty == Difficulty::Hard, "Difficulty should be Hard.");
    require(!difficulty.locked, "Difficulty should not be locked.");
}

void test_difficulty_rejects_invalid_value() {
    const MinecraftPacket packet{0x0A, {byte{0x04}, byte{0x00}}};
    const auto result = decode_difficulty_packet(packet, PacketDirection::ServerToClient);

    require(!result.has_value(), "Unknown Difficulty value should be rejected.");
}

void test_difficulty_is_clientbound_only() {
    const MinecraftPacket packet{0x0A, {byte{0x02}, byte{0x00}}};
    const auto result = decode_typed_play_packet(packet, PacketDirection::ClientToServer);

    require(result.has_value(), "Wrong-direction packet should remain unhandled.");
    require(!result->has_value(), "Difficulty should only be typed clientbound.");
}

void test_transformer_rewrites_difficulty_to_hard() {
    const MinecraftPacket packet{0x0A, {byte{0x01}, byte{0x01}}};
    const PlayPacketTransformConfig config{Difficulty::Hard, std::nullopt};
    const auto result = transform_play_packet(packet, PacketDirection::ServerToClient, config);
    require(result.has_value(), "Difficulty transformation should succeed.");
    require(result->action == PlayPacketTransformAction::Modify, "Non-Hard Difficulty should be modified.");
    require(result->packet.has_value(), "Modified Difficulty should contain a replacement packet.");
    require(result->packet->identifier == 0x0A, "Transformed Difficulty should preserve its packet identifier.");
    require(result->packet->payload == vector<byte>{byte{0x03}, byte{0x01}}, "Difficulty should become Hard while preserving locked.");
}

void test_transformer_leaves_hard_difficulty_unchanged() {
    const MinecraftPacket packet{0x0A, {byte{0x03}, byte{0x00}}};
    const PlayPacketTransformConfig config{Difficulty::Hard, std::nullopt};
    const auto result = transform_play_packet(packet, PacketDirection::ServerToClient, config);
    require(result.has_value(), "Hard Difficulty transformation should succeed.");
    require(result->action == PlayPacketTransformAction::Pass, "Already-Hard Difficulty should pass unchanged.");
    require(!result->packet.has_value(), "Pass result should not contain a replacement packet.");
}

void test_transformer_ignores_other_packets() {
    const MinecraftPacket packet{0x26, vector<byte>(8, byte{0x00})};
    const PlayPacketTransformConfig config{};
    const auto result = transform_play_packet(packet, PacketDirection::ServerToClient, config);
    require(result.has_value(), "Unhandled packet transformation should succeed.");
    require(result->action == PlayPacketTransformAction::Pass, "Unhandled packets should pass unchanged.");
}

void test_transformer_rejects_malformed_difficulty() {
    const MinecraftPacket packet{0x0A, {byte{0x04}, byte{0x00}}};
    const PlayPacketTransformConfig config{Difficulty::Hard, std::nullopt};
    const auto result = transform_play_packet(packet, PacketDirection::ServerToClient, config);
    require(!result.has_value(), "Malformed Difficulty should fail when Difficulty transformation is enabled.");
}

void test_transformer_ignores_client_to_server_same_identifier() {
    const MinecraftPacket packet{0x0A, {byte{0x04}, byte{0x00}}};
    const PlayPacketTransformConfig config{};
    const auto result = transform_play_packet(packet, PacketDirection::ClientToServer, config);
    require(result.has_value(), "Serverbound packet should not fail transformation because its ID matches clientbound Difficulty.");
    require(result->action == PlayPacketTransformAction::Pass, "Clientbound Difficulty transformation must not apply to serverbound packet 0x0A.");
}

void test_serverbound_held_item_slot() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x05}}};
    const auto result = decode_held_item_slot_packet(packet, PacketDirection::ClientToServer);
    require(result.has_value(), "Valid Held Item Slot should decode.");
    require(result->slot == 5, "Held Item Slot should preserve the selected hotbar slot.");
}

void test_typed_decoder_recognizes_held_item_slot() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x07}}};
    const auto result = decode_typed_play_packet(packet, PacketDirection::ClientToServer);
    require(result.has_value(), "Typed Held Item Slot decoding should succeed.");
    require(result->has_value(), "Held Item Slot should produce a typed packet.");
    require(holds_alternative<HeldItemSlotPacket>(**result), "Typed packet should contain HeldItemSlotPacket.");
    require(get<HeldItemSlotPacket>(**result).slot == 7, "Typed Held Item Slot should preserve its slot.");
}

void test_held_item_slot_rejects_invalid_slot() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x09}}};
    const auto result = decode_held_item_slot_packet(packet, PacketDirection::ClientToServer);
    require(!result.has_value(), "Held Item Slot above slot 8 should be rejected.");
}

void test_held_item_slot_rejects_trailing_data() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x03}, byte{0x00}}};
    const auto result = decode_held_item_slot_packet(packet, PacketDirection::ClientToServer);
    require(!result.has_value(), "Held Item Slot with trailing data should be rejected.");
    require(result.error() == PlayPacketDecodeError::TrailingPacketData, "Trailing Held Item Slot data should report TrailingPacketData.");
}

void test_transformer_rewrites_held_item_slot_to_zero() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x05}}};
    const PlayPacketTransformConfig config{std::nullopt, 0};
    const auto result = transform_play_packet(packet, PacketDirection::ClientToServer, config);
    require(result.has_value(), "Held Item Slot transformation should succeed.");
    require(result->action == PlayPacketTransformAction::Modify, "Non-zero slot should be modified.");
    require(result->packet.has_value(), "Modified Held Item Slot should contain a replacement packet.");
    require(result->packet->payload == vector<byte>{byte{0x00}, byte{0x00}}, "Held Item Slot should become zero.");
}

void test_transformer_leaves_slot_zero_unchanged() {
    const MinecraftPacket packet{0x34, {byte{0x00}, byte{0x00}}};
    const PlayPacketTransformConfig config{std::nullopt, 0};
    const auto result = transform_play_packet(packet, PacketDirection::ClientToServer, config);
    require(result.has_value(), "Slot zero transformation should succeed.");
    require(result->action == PlayPacketTransformAction::Pass, "Already-forced slot should pass unchanged.");
    require(!result->packet.has_value(), "Pass result should not contain a replacement packet.");
}

void test_transformer_does_nothing_without_configuration() {
    const MinecraftPacket difficulty_packet{0x0A, {byte{0x01}, byte{0x00}}};
    const MinecraftPacket held_item_slot_packet{0x34, {byte{0x00}, byte{0x05}}};
    const PlayPacketTransformConfig config{};

    const auto difficulty_result = transform_play_packet(difficulty_packet, PacketDirection::ServerToClient, config);
    const auto slot_result = transform_play_packet(held_item_slot_packet, PacketDirection::ClientToServer, config);

    require(difficulty_result.has_value(), "Unconfigured Difficulty transformation should succeed.");
    require(difficulty_result->action == PlayPacketTransformAction::Pass, "Difficulty should pass when no rule is configured.");
    require(!difficulty_result->packet.has_value(), "Unconfigured Difficulty should not produce a replacement packet.");

    require(slot_result.has_value(), "Unconfigured Held Item Slot transformation should succeed.");
    require(slot_result->action == PlayPacketTransformAction::Pass, "Held Item Slot should pass when no rule is configured.");
    require(!slot_result->packet.has_value(), "Unconfigured Held Item Slot should not produce a replacement packet.");
}

void test_transform_result_represents_drop() {
    const PlayPacketTransformResult result = PlayPacketTransformResult::drop();
    require(result.action == PlayPacketTransformAction::Drop, "Drop result should report Drop.");
    require(!result.packet.has_value(), "Drop result should not contain a replacement packet.");
}

}

int main() {
    test_clientbound_keep_alive();
    test_serverbound_keep_alive();
    test_keep_alive_rejects_wrong_direction();
    test_keep_alive_rejects_trailing_data();
    test_typed_decoder_recognizes_keep_alive();
    test_typed_decoder_ignores_unhandled_packet();
    test_typed_decoder_ignores_keep_alive_identifier_in_wrong_direction();
    test_typed_decoder_rejects_malformed_keep_alive();
    test_clientbound_difficulty();
    test_typed_decoder_recognizes_difficulty();
    test_difficulty_rejects_invalid_value();
    test_difficulty_is_clientbound_only();
    test_serverbound_held_item_slot();
    test_typed_decoder_recognizes_held_item_slot();
    test_held_item_slot_rejects_invalid_slot();
    test_held_item_slot_rejects_trailing_data();
    test_transformer_rewrites_difficulty_to_hard();
    test_transformer_leaves_hard_difficulty_unchanged();
    test_transformer_ignores_other_packets();
    test_transformer_rejects_malformed_difficulty();
    test_transformer_ignores_client_to_server_same_identifier();
    test_transformer_rewrites_held_item_slot_to_zero();
    test_transformer_leaves_slot_zero_unchanged();
    test_transform_result_represents_drop();
    test_transformer_does_nothing_without_configuration();
    return 0;
}
