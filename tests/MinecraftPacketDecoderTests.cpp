#include "protocol/MinecraftPacketDecoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_minecraft_packet;
using m1tmc::encode_varint;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_packet_identifier_and_payload() {
    const vector<byte> packet_data{
        byte{0x05},
        byte{0x10},
        byte{0x20},
        byte{0x30}
    };

    const auto result = decode_minecraft_packet(packet_data);

    require(result.has_value(), "Valid Minecraft packet should decode.");
    require(result->identifier == 0x05, "Packet identifier should decode correctly.");
    require(result->payload == vector<byte>({byte{0x10}, byte{0x20}, byte{0x30}}), "Packet payload should be preserved.");
}

void test_packet_without_payload() {
    const vector<byte> packet_data{
        byte{0x03}
    };

    const auto result = decode_minecraft_packet(packet_data);

    require(result.has_value(), "Packet containing only an identifier should decode.");
    require(result->identifier == 0x03, "Packet identifier should decode correctly.");
    require(result->payload.empty(), "Packet without payload should produce an empty payload.");
}

void test_multi_byte_identifier() {
    vector<byte> packet_data = encode_varint(300);
    packet_data.push_back(byte{0x42});

    const auto result = decode_minecraft_packet(packet_data);

    require(result.has_value(), "Multi-byte packet identifier should decode.");
    require(result->identifier == 300, "Multi-byte packet identifier should preserve its value.");
    require(result->payload == vector<byte>({byte{0x42}}), "Payload after multi-byte identifier should be preserved.");
}

void test_incomplete_identifier() {
    const vector<byte> packet_data{
        byte{0x80}
    };

    const auto result = decode_minecraft_packet(packet_data);

    require(!result.has_value(), "Incomplete packet identifier should be rejected.");
}

void test_malformed_identifier() {
    const vector<byte> packet_data{
        byte{0x80},
        byte{0x80},
        byte{0x80},
        byte{0x80},
        byte{0x10}
    };

    const auto result = decode_minecraft_packet(packet_data);

    require(!result.has_value(), "Malformed packet identifier should be rejected.");
}

void test_negative_identifier() {
    const vector<byte> packet_data = encode_varint(-1);

    const auto result = decode_minecraft_packet(packet_data);

    require(!result.has_value(), "Negative packet identifier should be rejected.");
}

}

int main() {
    test_packet_identifier_and_payload();
    test_packet_without_payload();
    test_multi_byte_identifier();
    test_incomplete_identifier();
    test_malformed_identifier();
    test_negative_identifier();
    return 0;
}
