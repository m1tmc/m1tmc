#include "interception/StatusPacketInterceptor.hpp"

#include "protocol/status/StatusPacketDecoder.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_status_response_packet;
using m1tmc::intercept_server_status_packet;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

vector<byte> create_status_response_packet(const string& response_json) {
    vector<byte> packet_data{byte{0x00}, byte{static_cast<unsigned char>(response_json.size())}};

    for (const char character : response_json) {
        packet_data.push_back(byte{static_cast<unsigned char>(character)});
    }

    return packet_data;
}

void test_status_response_replacement() {
    const vector<byte> packet_data = create_status_response_packet(R"({"description":"A Minecraft Server"})");
    const auto result = intercept_server_status_packet(packet_data, "Intercepted by m1tmc");

    require(result.has_value(), "Status Response interception should succeed.");
    require(result->has_value(), "Status Response should be replaced.");

    const auto decoded_response = decode_status_response_packet(**result);

    require(decoded_response.has_value(), "Replacement Status Response should decode.");
    require(decoded_response->response_json == R"({"description":"Intercepted by m1tmc"})", "Replacement description should be present.");
}

void test_status_ping_passes_unchanged() {
    const vector<byte> packet_data{byte{0x01}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x2A}};
    const auto result = intercept_server_status_packet(packet_data, "Intercepted by m1tmc");

    require(result.has_value(), "Status Ping interception should succeed.");
    require(!result->has_value(), "Status Ping should not be replaced.");
}

}

int main() {
    test_status_response_replacement();
    test_status_ping_passes_unchanged();
    return 0;
}
