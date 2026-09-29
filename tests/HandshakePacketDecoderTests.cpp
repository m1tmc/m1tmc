#include "protocol/HandshakePacketDecoder.hpp"

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>

namespace {

using m1tmc::HandshakeIntent;
using m1tmc::decode_handshake_packet;
using std::array;
using std::byte;
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_status_handshake() {
    const array packet_data{
        byte{0x00},
        byte{0x84}, byte{0x06},
        byte{0x09},
        byte{'l'}, byte{'o'}, byte{'c'}, byte{'a'}, byte{'l'}, byte{'h'}, byte{'o'}, byte{'s'}, byte{'t'},
        byte{0x63}, byte{0xDD},
        byte{0x01}
    };

    const auto result = decode_handshake_packet(packet_data);

    require(result.has_value(), "Valid handshake should decode.");
    require(result->protocol_version == 772, "Protocol version should decode correctly.");
    require(result->server_address == "localhost", "Server address should decode correctly.");
    require(result->server_port == 25565, "Server port should decode correctly.");
    require(result->intent == HandshakeIntent::Status, "Handshake intent should be Status.");
}

void test_invalid_handshake_intent() {
    const array packet_data{
        byte{0x00},
        byte{0x84}, byte{0x06},
        byte{0x09},
        byte{'l'}, byte{'o'}, byte{'c'}, byte{'a'}, byte{'l'}, byte{'h'}, byte{'o'}, byte{'s'}, byte{'t'},
        byte{0x63}, byte{0xDD},
        byte{0x04}
    };

    const auto result = decode_handshake_packet(packet_data);

    require(!result.has_value(), "Unknown handshake intent should be rejected.");
}

}

int main() {
    test_status_handshake();
    test_invalid_handshake_intent();
    return 0;
}
