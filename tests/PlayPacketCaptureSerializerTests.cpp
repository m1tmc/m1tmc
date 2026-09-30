#include "capture/PlayPacketCaptureSerializer.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>
#include <optional>

namespace {

using m1tmc::PacketDirection;
using m1tmc::PacketContext;
using m1tmc::ProtocolState;

constexpr PacketContext CLIENTBOUND{772, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{772, ProtocolState::Play, PacketDirection::ClientToServer};
using m1tmc::PlayPacketObservation;
using m1tmc::serialize_play_packet_observation_json;
using nlohmann::json;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_known_packet_serialization() {
    const PlayPacketObservation observation{CLIENTBOUND, 0x2B, "login", vector<byte>{byte{0x00}, byte{0x7F}, byte{0x80}, byte{0xFF}}};
    const json record = json::parse(serialize_play_packet_observation_json(observation));
    require(record["direction"] == "server_to_client", "Capture should serialize server-to-client direction.");
    require(record["id"] == 0x2B, "Capture should serialize packet identifier.");
    require(record["name"] == "login", "Capture should serialize packet name.");
    require(record["payload_size"] == 4, "Capture should serialize payload size.");
}

void test_client_to_server_direction() {
    const PlayPacketObservation observation{SERVERBOUND, 0x1F, "look", {}};
    const json record = json::parse(serialize_play_packet_observation_json(observation));
    require(record["direction"] == "client_to_server", "Capture should serialize client-to-server direction.");
    require(record["payload_size"] == 0, "Empty payload should have size zero.");
}

void test_unknown_packet_has_null_name() {
    const PlayPacketObservation observation{CLIENTBOUND, 0x7FFFFFFF, std::nullopt, vector<byte>{byte{0x42}}};
    const json record = json::parse(serialize_play_packet_observation_json(observation));
    require(record["name"].is_null(), "Unknown packet should serialize its name as null.");
    require(record["payload_size"] == 1, "Unknown packet payload size should still be serialized.");
}

}

int main() {
    test_known_packet_serialization();
    test_client_to_server_direction();
    test_unknown_packet_has_null_name();
    return 0;
}
