#include "protocol/status/StatusPacketDecoder.hpp"

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_status_ping_packet;
using m1tmc::decode_status_request_packet;
using m1tmc::decode_status_response_packet;
using std::array;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

vector<byte> create_status_response_packet_data(const string& response_json) {
    require(response_json.size() < 128, "Status response fixture must use a single-byte string length.");

    vector<byte> packet_data{byte{0x00}, byte{static_cast<unsigned char>(response_json.size())}};

    for (const char character : response_json) {
        packet_data.push_back(byte{static_cast<unsigned char>(character)});
    }

    return packet_data;
}

void test_status_request() {
    const array packet_data{byte{0x00}};
    const auto result = decode_status_request_packet(packet_data);

    require(result.has_value(), "Valid Status Request should decode.");
}

void test_status_response() {
    const string response_json = R"({"version":{"name":"1.21.8","protocol":772}})";
    const vector<byte> packet_data = create_status_response_packet_data(response_json);
    const auto result = decode_status_response_packet(packet_data);

    require(result.has_value(), "Valid Status Response should decode.");
    require(result->response_json == response_json, "Status Response JSON should decode unchanged.");
}

void test_status_ping() {
    const array packet_data{byte{0x01}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x00}, byte{0x2A}};
    const auto result = decode_status_ping_packet(packet_data);

    require(result.has_value(), "Valid Status Ping should decode.");
    require(result->payload == 42, "Status Ping payload should decode to 42.");
}

}

int main() {
    test_status_request();
    test_status_response();
    test_status_ping();
    return 0;
}
