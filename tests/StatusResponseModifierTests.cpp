#include "protocol/status/StatusResponseModifier.hpp"

#include <stdexcept>
#include <string>

namespace {

using m1tmc::StatusResponsePacket;
using m1tmc::replace_status_response_description;
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_description_replacement() {
    const StatusResponsePacket status_response_packet{
        R"({"version":{"name":"Paper 1.21.8","protocol":772},"description":"A Minecraft Server","players":{"max":20,"online":0}})"
    };

    const auto result = replace_status_response_description(status_response_packet, "Intercepted by m1tmc");

    require(result.has_value(), "Valid Status Response JSON should be modified.");
    require(result->response_json == R"({"version":{"name":"Paper 1.21.8","protocol":772},"description":"Intercepted by m1tmc","players":{"max":20,"online":0}})", "Status description should be replaced without changing unrelated fields.");
}

void test_invalid_json() {
    const StatusResponsePacket status_response_packet{"not json"};
    const auto result = replace_status_response_description(status_response_packet, "Intercepted by m1tmc");

    require(!result.has_value(), "Invalid Status Response JSON should be rejected.");
}

}

int main() {
    test_description_replacement();
    test_invalid_json();
    return 0;
}
