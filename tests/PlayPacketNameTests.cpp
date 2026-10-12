#include "protocol/play/PlayPacketName.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <stdexcept>
#include <string>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::get_play_packet_name;
using m1tmc::PacketDirection;
using m1tmc::PacketContext;
using m1tmc::ProtocolState;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_clientbound_packet_names() {
    const auto login = get_play_packet_name(0x2B, CLIENTBOUND);
    const auto relative_move = get_play_packet_name(0x2E, CLIENTBOUND);
    const auto metadata = get_play_packet_name(0x5C, CLIENTBOUND);
    const auto last_packet = get_play_packet_name(0x85, CLIENTBOUND);

    require(login && *login == "login", "Clientbound Login packet name should resolve.");
    require(relative_move && *relative_move == "rel_entity_move", "Clientbound relative movement packet name should resolve.");
    require(metadata && *metadata == "entity_metadata", "Clientbound entity metadata packet name should resolve.");
    require(last_packet && *last_packet == "show_dialog", "Last clientbound Play packet should resolve.");
}

void test_serverbound_packet_names() {
    const auto keep_alive = get_play_packet_name(0x1B, SERVERBOUND);
    const auto look = get_play_packet_name(0x1F, SERVERBOUND);
    const auto last_packet = get_play_packet_name(0x41, SERVERBOUND);

    require(keep_alive && *keep_alive == "keep_alive", "Serverbound Keep Alive packet name should resolve.");
    require(look && *look == "look", "Serverbound Look packet name should resolve.");
    require(last_packet && *last_packet == "custom_click_action", "Last serverbound Play packet should resolve.");
}

void test_same_identifier_depends_on_direction() {
    const auto clientbound = get_play_packet_name(0x1F, CLIENTBOUND);
    const auto serverbound = get_play_packet_name(0x1F, SERVERBOUND);

    require(clientbound && *clientbound == "sync_entity_position", "Clientbound 0x1F should resolve correctly.");
    require(serverbound && *serverbound == "look", "Serverbound 0x1F should resolve correctly.");
}

void test_unknown_packet_identifiers() {
    require(!get_play_packet_name(-1, CLIENTBOUND), "Negative clientbound packet ID should not resolve.");
    require(!get_play_packet_name(0x86, CLIENTBOUND), "Out-of-range clientbound packet ID should not resolve.");
    require(!get_play_packet_name(0x42, SERVERBOUND), "Out-of-range serverbound packet ID should not resolve.");
}

}

int main() {
    test_clientbound_packet_names();
    test_serverbound_packet_names();
    test_same_identifier_depends_on_direction();
    test_unknown_packet_identifiers();
    return 0;
}
