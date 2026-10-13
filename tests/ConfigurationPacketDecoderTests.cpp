#include "TestSupport.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::test::require;
using m1tmc::decode_configuration_packet_identifier;
using m1tmc::decode_finish_configuration_packet;
using std::byte;
using std::string;
using std::vector;

void test_configuration_packet_identifier() {
    const vector<byte> packet_data{
        byte{0x03}
    };

    const auto result = decode_configuration_packet_identifier(packet_data);

    require(result.has_value(), "Configuration packet identifier should decode.");
    require(*result == 0x03, "Finish Configuration packet identifier should be 0x03.");
}

void test_finish_configuration() {
    const vector<byte> packet_data{
        byte{0x03}
    };

    const auto result = decode_finish_configuration_packet(packet_data, {772, m1tmc::ProtocolState::Configuration, m1tmc::PacketDirection::ClientToServer});

    require(result.has_value(), "Valid Finish Configuration should decode.");
}

void test_finish_configuration_rejects_wrong_identifier() {
    const vector<byte> packet_data{
        byte{0x02}
    };

    const auto result = decode_finish_configuration_packet(packet_data, {772, m1tmc::ProtocolState::Configuration, m1tmc::PacketDirection::ClientToServer});

    require(!result.has_value(), "Wrong Finish Configuration identifier should be rejected.");
}

void test_finish_configuration_rejects_trailing_data() {
    const vector<byte> packet_data{
        byte{0x03},
        byte{0x00}
    };

    const auto result = decode_finish_configuration_packet(packet_data, {772, m1tmc::ProtocolState::Configuration, m1tmc::PacketDirection::ClientToServer});

    require(!result.has_value(), "Finish Configuration with trailing data should be rejected.");
}

}

int main() {
    test_configuration_packet_identifier();
    test_finish_configuration();
    test_finish_configuration_rejects_wrong_identifier();
    test_finish_configuration_rejects_trailing_data();
    return 0;
}
