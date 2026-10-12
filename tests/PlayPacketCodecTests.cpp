#include "codec/MinecraftCompression.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "protocol/play/PlayPacketObserver.hpp"
#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformApplier.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::apply_play_packet_transform;
using m1tmc::decode_difficulty_packet;
using m1tmc::decode_held_item_slot_packet;
using m1tmc::decode_keep_alive_packet;
using m1tmc::decode_typed_play_packet;
using m1tmc::Difficulty;
using m1tmc::DifficultyPacket;
using m1tmc::encode_compressed_packet;
using m1tmc::encode_difficulty_packet;
using m1tmc::encode_held_item_slot_packet;
using m1tmc::encode_minecraft_packet;
using m1tmc::get_play_packet_name;
using m1tmc::HeldItemSlotPacket;
using m1tmc::make_play_packet_observation;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDecodeError;
using m1tmc::PlayPacketEncodeError;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformConfig;
using m1tmc::PlayPacketTransformError;
using m1tmc::ProtocolState;
using m1tmc::transform_play_packet;
using std::array;
using std::byte;
using std::int32_t;
using std::nullopt;
using std::optional;
using std::runtime_error;
using std::string;
using std::uint16_t;
using std::vector;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

void test_difficulty_wire_bytes_and_round_trips() {
    for (int32_t value = 0; value <= 3; ++value) {
        for (const bool locked : {false, true}) {
            const DifficultyPacket original{static_cast<Difficulty>(value), locked};
            const auto encoded = encode_difficulty_packet(original, CLIENTBOUND);
            require(encoded.has_value(), "Difficulty encoding should succeed for all supported values.");
            require(encoded->identifier == 0x0A, "Difficulty must use the protocol-772 clientbound ID.");
            const vector<byte> expected{byte{static_cast<unsigned char>(value)}, byte{static_cast<unsigned char>(locked)}};
            require(encoded->payload == expected, "Difficulty must match independently specified wire bytes.");
            const auto decoded = decode_difficulty_packet(*encoded, CLIENTBOUND);
            require(decoded && decoded->difficulty == original.difficulty && decoded->locked == locked, "Difficulty should round-trip.");
        }
    }
}

void test_slot_wire_bytes_and_round_trips() {
    for (uint16_t slot = 0; slot <= 8; ++slot) {
        const auto encoded = encode_held_item_slot_packet(HeldItemSlotPacket{slot}, SERVERBOUND);
        require(encoded.has_value(), "All nine hotbar slots should encode.");
        require(encoded->identifier == 0x34, "Held Item Slot must use the protocol-772 serverbound ID.");
        require(encoded->payload == vector<byte>{byte{0}, byte{static_cast<unsigned char>(slot)}}, "Slot must use a two-byte big-endian field.");
        const auto decoded = decode_held_item_slot_packet(*encoded, SERVERBOUND);
        require(decoded && decoded->slot == slot, "Slot should round-trip.");
    }
}

void test_encoder_validation() {
    for (const int32_t value : {-1, 4, 256}) {
        const auto result = encode_difficulty_packet(DifficultyPacket{static_cast<Difficulty>(value), false}, CLIENTBOUND);
        require(!result && result.error() == PlayPacketEncodeError::InvalidPacketData, "Invalid enum values must not be serialized.");
    }
    for (const uint16_t slot : array<uint16_t, 3>{9, 256, 65535}) {
        const auto result = encode_held_item_slot_packet(HeldItemSlotPacket{slot}, SERVERBOUND);
        require(!result && result.error() == PlayPacketEncodeError::InvalidPacketData, "Invalid slots must not be serialized.");
    }
    require(!encode_difficulty_packet(DifficultyPacket{Difficulty::Easy, false}, SERVERBOUND), "Difficulty encoding must reject the wrong direction.");
    require(!encode_held_item_slot_packet(HeldItemSlotPacket{0}, CLIENTBOUND), "Slot encoding must reject the wrong direction.");
}

void test_context_is_required_for_interpretation() {
    const MinecraftPacket difficulty{0x0A, {byte{2}, byte{1}}};
    const MinecraftPacket slot{0x34, {byte{0}, byte{5}}};
    const PlayPacketTransformConfig config{Difficulty::Hard, 0};
    const array unsupported_contexts{
        PacketContext{773, ProtocolState::Play, PacketDirection::ServerToClient},
        PacketContext{-1, ProtocolState::Play, PacketDirection::ServerToClient},
        PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Handshake, PacketDirection::ServerToClient},
        PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Status, PacketDirection::ServerToClient},
        PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Login, PacketDirection::ServerToClient},
        PacketContext{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Configuration, PacketDirection::ServerToClient}
    };
    for (auto context : unsupported_contexts) {
        for (const auto direction : {PacketDirection::ServerToClient, PacketDirection::ClientToServer}) {
            context.direction = direction;
            const auto& packet = direction == PacketDirection::ServerToClient ? difficulty : slot;
            require(!get_play_packet_name(packet.identifier, context), "Other versions/states must not use Play names from 772.");
            const auto typed = decode_typed_play_packet(packet, context);
            require(typed && !typed->has_value(), "Unsupported context must stay opaque to optional decoding.");
            const auto transformed = transform_play_packet(packet, context, config);
            require(transformed && transformed->action == PlayPacketTransformAction::Pass && !transformed->packet, "Unsupported context must not trigger configured rules.");
            const auto observation = make_play_packet_observation(packet, context);
            require(!observation.name && observation.payload == packet.payload, "Opaque observation must preserve bytes.");
            require(observation.context.protocol_version == context.protocol_version && observation.context.state == context.state && observation.context.direction == context.direction, "Observation must preserve its complete context.");
            const auto decoded = decode_difficulty_packet(packet, context);
            require(!decoded && decoded.error() == PlayPacketDecodeError::UnsupportedPacketContext, "Explicit typed decoding must report unsupported context.");
            const auto encoded = encode_difficulty_packet(DifficultyPacket{Difficulty::Easy, false}, context);
            require(!encoded && encoded.error() == PlayPacketEncodeError::UnsupportedPacketContext, "Typed encoding must reject unsupported context.");
            require(!encode_held_item_slot_packet(HeldItemSlotPacket{0}, context), "Slot encoding must reject unsupported context.");
            require(!decode_held_item_slot_packet(slot, context), "Slot decoding must reject unsupported context.");
            require(!decode_keep_alive_packet(MinecraftPacket{0x26, vector<byte>(8)}, context), "Keep Alive decoding must reject unsupported context.");
        }
    }
}

void test_malformed_typed_payloads() {
    for (const auto& payload : vector<vector<byte>>{{}, {byte{2}}, {byte{2}, byte{0}, byte{0}}}) {
        require(!decode_difficulty_packet(MinecraftPacket{0x0A, payload}, CLIENTBOUND), "Truncated/trailing Difficulty fields must be rejected.");
    }
    for (const auto& payload : vector<vector<byte>>{{}, {byte{0}}, {byte{0}, byte{1}, byte{0}}, {byte{0xFF}, byte{0xFF}}}) {
        require(!decode_held_item_slot_packet(MinecraftPacket{0x34, payload}, SERVERBOUND), "Truncated/trailing/negative slot fields must be rejected.");
    }
}

void test_pass_preserves_wire_bytes() {
    const array packets{
        MinecraftPacket{0x7FFF, {byte{0x80}, byte{0}, byte{0xFF}}},
        MinecraftPacket{0x18, {byte{0xFF}}},
        MinecraftPacket{0x0A, {byte{0x82}, byte{0}, byte{1}}},
        MinecraftPacket{0x0A, {byte{4}}}
    };
    for (const auto& packet : packets) {
        const auto original = encode_minecraft_packet(packet);
        require(original.has_value(), "Generic packet should encode without typed interpretation.");
        const auto transform = transform_play_packet(packet, CLIENTBOUND, PlayPacketTransformConfig{});
        require(transform && transform->action == PlayPacketTransformAction::Pass, "Disabled rules must pass even malformed typed data.");
        for (const optional<int32_t> threshold : {optional<int32_t>{}, optional<int32_t>{1}, optional<int32_t>{256}}) {
            auto wire = *original;
            if (threshold) {
                const auto compressed = encode_compressed_packet(wire, *threshold);
                require(compressed.has_value(), "Compression fixture should encode.");
                wire = *compressed;
            }
            const auto applied = apply_play_packet_transform(wire, *transform, threshold);
            require(applied && applied->has_value() && **applied == wire, "Pass must preserve original encoded/compressed bytes exactly.");
        }
    }
    const PlayPacketTransformConfig enabled{Difficulty::Hard, 0};
    for (const auto& packet : {packets[0], packets[1]}) {
        const auto result = transform_play_packet(packet, CLIENTBOUND, enabled);
        require(result && result->action == PlayPacketTransformAction::Pass, "Enabled rules must leave untargeted packets alone.");
        const auto typed = decode_typed_play_packet(packet, CLIENTBOUND);
        require(typed && !typed->has_value(), "Unknown and known-but-untyped packets must remain opaque.");
    }
    const auto unchanged = transform_play_packet(packets[2], CLIENTBOUND, PlayPacketTransformConfig{Difficulty::Normal, nullopt});
    require(unchanged && unchanged->action == PlayPacketTransformAction::Pass, "Already-matching values must not be reserialized.");
}

void test_invalid_policy_never_emits_a_packet() {
    const auto difficulty = transform_play_packet(MinecraftPacket{0x0A, {byte{1}, byte{0}}}, CLIENTBOUND, PlayPacketTransformConfig{static_cast<Difficulty>(4), nullopt});
    require(!difficulty && difficulty.error() == PlayPacketTransformError::PacketEncodingFailed, "Invalid configured difficulty must fail encoding.");
    const auto slot = transform_play_packet(MinecraftPacket{0x34, {byte{0}, byte{5}}}, SERVERBOUND, PlayPacketTransformConfig{nullopt, 9});
    require(!slot && slot.error() == PlayPacketTransformError::PacketEncodingFailed, "Invalid configured slot must fail encoding.");
    const auto opposite = transform_play_packet(MinecraftPacket{0x0A, {}}, SERVERBOUND, PlayPacketTransformConfig{Difficulty::Hard, 0});
    require(opposite && opposite->action == PlayPacketTransformAction::Pass, "Even enabled rules must respect direction.");
}

}

int main() {
    test_difficulty_wire_bytes_and_round_trips();
    test_slot_wire_bytes_and_round_trips();
    test_encoder_validation();
    test_context_is_required_for_interpretation();
    test_malformed_typed_payloads();
    test_pass_preserves_wire_bytes();
    test_invalid_policy_never_emits_a_packet();
}
