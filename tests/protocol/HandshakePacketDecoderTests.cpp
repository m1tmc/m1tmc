// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <array>
#include <cstddef>
#include <string>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::decode_handshake_packet;
using m1tmc::encode_handshake_packet;
using m1tmc::HandshakeIntent;
using m1tmc::HandshakePacket;
using std::array;
using std::byte;
using std::string;

void test_status_handshake() {
    const array packet_data{
        byte{0x00},
        byte{0x84},
        byte{0x06},
        byte{0x09},
        byte{'l'},
        byte{'o'},
        byte{'c'},
        byte{'a'},
        byte{'l'},
        byte{'h'},
        byte{'o'},
        byte{'s'},
        byte{'t'},
        byte{0x63},
        byte{0xDD},
        byte{0x01}
    };

    const auto result = decode_handshake_packet(packet_data);

    require(result.has_value(), "Valid handshake should decode.");
    require(result->protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, "Protocol version should decode correctly.");
    require(result->server_address == "localhost", "Server address should decode correctly.");
    require(result->server_port == 25565, "Server port should decode correctly.");
    require(result->intent == HandshakeIntent::Status, "Handshake intent should be Status.");
}

void test_invalid_handshake_intent() {
    const array packet_data{
        byte{0x00},
        byte{0x84},
        byte{0x06},
        byte{0x09},
        byte{'l'},
        byte{'o'},
        byte{'c'},
        byte{'a'},
        byte{'l'},
        byte{'h'},
        byte{'o'},
        byte{'s'},
        byte{'t'},
        byte{0x63},
        byte{0xDD},
        byte{0x04}
    };

    const auto result = decode_handshake_packet(packet_data);

    require(!result.has_value(), "Unknown handshake intent should be rejected.");
}

void test_handshake_round_trip() {
    for (const auto protocol : {47, 769, m1tmc::default_protocol_version()}) {
        const HandshakePacket original_packet{protocol, "server", 25565, HandshakeIntent::Login};

        const auto encoded_packet = encode_handshake_packet(original_packet);

        require(encoded_packet.has_value(), "Valid handshake should encode.");

        const auto decoded_packet = decode_handshake_packet(*encoded_packet);

        require(decoded_packet.has_value(), "Encoded handshake should decode.");
        require(decoded_packet->protocol_version == original_packet.protocol_version, "Protocol detection must retain the actual handshake version across supported releases.");
        require(decoded_packet->server_address == original_packet.server_address, "Server address should survive round trip.");
        require(decoded_packet->server_port == original_packet.server_port, "Server port should survive round trip.");
        require(decoded_packet->intent == original_packet.intent, "Handshake intent should survive round trip.");
    }
}

}

int main() {
    test_status_handshake();
    test_invalid_handshake_intent();
    test_handshake_round_trip();

    return 0;
}
