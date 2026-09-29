#include "protocol/play/PlayPacketObserver.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using m1tmc::make_play_packet_observation;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using std::byte;
using std::move;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_known_clientbound_packet() {
    MinecraftPacket packet{
        0x2B,
        vector<byte>{byte{0x01}, byte{0x02}}
    };

    const auto observation =
        make_play_packet_observation(move(packet), PacketDirection::ServerToClient);

    require(
        observation.direction == PacketDirection::ServerToClient,
        "Observation should preserve packet direction."
    );

    require(
        observation.identifier == 0x2B,
        "Observation should preserve packet identifier."
    );

    require(
        observation.name && *observation.name == "login",
        "Known packet identifier should resolve its name."
    );

    require(
        observation.payload == vector<byte>{byte{0x01}, byte{0x02}},
        "Observation should preserve packet payload."
    );
}

void test_packet_name_depends_on_direction() {
    const auto clientbound = make_play_packet_observation(
        MinecraftPacket{0x1F, {}},
        PacketDirection::ServerToClient
    );

    const auto serverbound = make_play_packet_observation(
        MinecraftPacket{0x1F, {}},
        PacketDirection::ClientToServer
    );

    require(
        clientbound.name && *clientbound.name == "sync_entity_position",
        "Clientbound packet name should use the clientbound registry."
    );

    require(
        serverbound.name && *serverbound.name == "look",
        "Serverbound packet name should use the serverbound registry."
    );
}

void test_unknown_packet() {
    const auto observation = make_play_packet_observation(
        MinecraftPacket{0x7FFFFFFF, {byte{0x42}}},
        PacketDirection::ServerToClient
    );

    require(
        !observation.name,
        "Unknown packet identifier should not have a packet name."
    );

    require(
        observation.payload == vector<byte>{byte{0x42}},
        "Unknown packet payload should still be preserved."
    );
}

}

int main() {
    test_known_clientbound_packet();
    test_packet_name_depends_on_direction();
    test_unknown_packet();
    return 0;
}
