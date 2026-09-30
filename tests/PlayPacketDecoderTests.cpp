#include "protocol/play/PlayPacketDecoder.hpp"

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
    return 0;
}
