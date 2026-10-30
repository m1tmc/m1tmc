// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

namespace {

using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::validate_play_packet;
using m1tmc::test::require;
using std::byte;
using std::vector;

constexpr PacketContext C2S{772, ProtocolState::Play, PacketDirection::ClientToServer};
constexpr PacketContext S2C{772, ProtocolState::Play, PacketDirection::ServerToClient};

void test_payload_validation() {
    for (unsigned slot = 0; slot <= 8; ++slot) {
        require(validate_play_packet({0x34, {byte{0}, static_cast<byte>(slot)}}, C2S).has_value(), "Every hotbar slot must validate through the schema.");
    }
    for (const auto& payload : vector<vector<byte>>{{}, {byte{0}}, {byte{0}, byte{9}}, {byte{255}, byte{255}}, {byte{0}, byte{1}, byte{0}}}) {
        require(!validate_play_packet({0x34, payload}, C2S), "Invalid ranges, missing and trailing bytes must fail validation.");
    }
    for (unsigned difficulty = 0; difficulty <= 3; ++difficulty) {
        for (unsigned locked = 0; locked <= 1; ++locked) {
            require(validate_play_packet({0x0a, {static_cast<byte>(difficulty), static_cast<byte>(locked)}}, S2C).has_value(),
                "Enum values and boolean fields must validate together.");
        }
    }
    for (const auto& payload : vector<vector<byte>>{{byte{4}, byte{0}}, {byte{1}}, {byte{1}, byte{2}}, {byte{1}, byte{0}, byte{0}}}) {
        require(!validate_play_packet({0x0a, payload}, S2C), "Invalid enum values, booleans and lengths must be rejected.");
    }
    for (const auto context : {C2S, S2C}) {
        const auto id = context.direction == PacketDirection::ClientToServer ? m1tmc::test::v772::SERVERBOUND_KEEP_ALIVE_PACKET_IDENTIFIER
                                                                             : m1tmc::test::v772::CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;
        for (std::size_t size : {0, 7, 8, 9}) {
            require(validate_play_packet({id, vector<byte>(size)}, context).has_value() == (size == 8),
                "Keep-alive layouts must consume exactly eight bytes in either direction.");
        }
    }
}

void test_editing_and_context() {
    const MinecraftPacket original{0x34, {byte{0}, byte{5}}};
    const auto edited = m1tmc::edit_packet_field(original, C2S, "slotId=8");

    require(edited && *edited == vector<byte>{byte{0}, byte{8}} && original.payload[1] == byte{5},
        "General field editing must preserve the source and produce exact replacement bytes.");
    require(m1tmc::encode_injected_packet({original.identifier, *edited}, C2S, {}).has_value(), "Validated edited packets must remain injectable.");
    require(!m1tmc::encode_injected_packet({0x34, {byte{0}, byte{9}}}, C2S, {}), "Injection must preserve semantic range checks.");

    const MinecraftPacket opaque{0x7fff, {byte{255}, byte{0}}};

    require(validate_play_packet(opaque, C2S).has_value(), "Unknown packet layouts must remain opaque.");

    auto unsupported = C2S;
    unsupported.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

    require(validate_play_packet({0x34, {}}, unsupported).has_value() && !m1tmc::encode_injected_packet(opaque, unsupported, {}),
        "Unknown protocols must permit observation and prohibit injection.");
    require(validate_play_packet({0x34, {}}, S2C).has_value(), "A colliding ID must not borrow another direction's validation.");
}

void test_hex_input_rules() {
    require(m1tmc::decode_hex("00aAFF", 3) == vector<byte>{byte{0}, byte{170}, byte{255}}, "Hex parsing must accept both cases and preserve all bytes.");
    require(
        m1tmc::decode_hex("00 aa\tff\n", 3, true).has_value() && !m1tmc::decode_hex("00 aa", 3), "Whitespace must be accepted only by callers that enable it.");

    for (const auto text : {"0", "0g", "0x00", "-", "00\v00"}) {
        require(!m1tmc::decode_hex(text, 8, true), "Malformed hex and unsupported whitespace must be rejected.");
    }

    require(!m1tmc::decode_hex("0001", 1) && m1tmc::decode_hex("", 0).has_value(), "Byte limits and empty payloads must be distinct.");

    std::string output = "prefix:";
    m1tmc::append_hex(output, vector<byte>{byte{0}, byte{170}, byte{255}});

    require(output == "prefix:00aaff", "Hex appending must preserve existing text and use canonical lowercase digits.");
}

}

int main() {
    test_payload_validation();
    test_editing_and_context();
    test_hex_input_rules();
}
