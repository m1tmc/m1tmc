#include "protocol/play/PlayPacketDecoder.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_keep_alive_packet;
using m1tmc::PacketDirection;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void append_signed_64_bit_integer(vector<byte>& packet_data, std::int64_t value) {
    const std::uint64_t encoded_value = static_cast<std::uint64_t>(value);

    for (int shift = 56; shift >= 0; shift -= 8) {
        packet_data.push_back(byte{static_cast<unsigned char>((encoded_value >> shift) & 0xFF)});
    }
}

void test_clientbound_keep_alive() {
    vector<byte> packet_data{byte{0x26}};
    append_signed_64_bit_integer(packet_data, 123456789);

    const auto result = decode_keep_alive_packet(packet_data, PacketDirection::ServerToClient);

    require(result.has_value(), "Valid clientbound Keep Alive should decode.");
    require(result->identifier == 123456789, "Clientbound Keep Alive identifier should decode correctly.");
}

void test_serverbound_keep_alive() {
    vector<byte> packet_data{byte{0x1B}};
    append_signed_64_bit_integer(packet_data, -123456789);

    const auto result = decode_keep_alive_packet(packet_data, PacketDirection::ClientToServer);

    require(result.has_value(), "Valid serverbound Keep Alive should decode.");
    require(result->identifier == -123456789, "Serverbound Keep Alive identifier should decode correctly.");
}

void test_keep_alive_rejects_wrong_direction() {
    vector<byte> packet_data{byte{0x26}};
    append_signed_64_bit_integer(packet_data, 123);

    const auto result = decode_keep_alive_packet(packet_data, PacketDirection::ClientToServer);

    require(!result.has_value(), "Keep Alive with the wrong directional packet identifier should be rejected.");
}

void test_keep_alive_rejects_trailing_data() {
    vector<byte> packet_data{byte{0x26}};
    append_signed_64_bit_integer(packet_data, 123);
    packet_data.push_back(byte{0x00});

    const auto result = decode_keep_alive_packet(packet_data, PacketDirection::ServerToClient);

    require(!result.has_value(), "Keep Alive with trailing data should be rejected.");
}

}

int main() {
    test_clientbound_keep_alive();
    test_serverbound_keep_alive();
    test_keep_alive_rejects_wrong_direction();
    test_keep_alive_rejects_trailing_data();
    return 0;
}
