#include "protocol/play/PlayPacketName.hpp"

#include <stdexcept>
#include <string>

namespace {

using m1tmc::get_play_packet_name;
using m1tmc::PacketDirection;
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_clientbound_packet_names() {
    const auto login = get_play_packet_name(0x2B, PacketDirection::ServerToClient);
    const auto relative_move = get_play_packet_name(0x2E, PacketDirection::ServerToClient);
    const auto metadata = get_play_packet_name(0x5C, PacketDirection::ServerToClient);
    const auto last_packet = get_play_packet_name(0x85, PacketDirection::ServerToClient);

    require(login && *login == "login", "Clientbound Login packet name should resolve.");
    require(relative_move && *relative_move == "rel_entity_move", "Clientbound relative movement packet name should resolve.");
    require(metadata && *metadata == "entity_metadata", "Clientbound entity metadata packet name should resolve.");
    require(last_packet && *last_packet == "show_dialog", "Last clientbound Play packet should resolve.");
}

void test_serverbound_packet_names() {
    const auto keep_alive = get_play_packet_name(0x1B, PacketDirection::ClientToServer);
    const auto look = get_play_packet_name(0x1F, PacketDirection::ClientToServer);
    const auto last_packet = get_play_packet_name(0x41, PacketDirection::ClientToServer);

    require(keep_alive && *keep_alive == "keep_alive", "Serverbound Keep Alive packet name should resolve.");
    require(look && *look == "look", "Serverbound Look packet name should resolve.");
    require(last_packet && *last_packet == "custom_click_action", "Last serverbound Play packet should resolve.");
}

void test_same_identifier_depends_on_direction() {
    const auto clientbound = get_play_packet_name(0x1F, PacketDirection::ServerToClient);
    const auto serverbound = get_play_packet_name(0x1F, PacketDirection::ClientToServer);

    require(clientbound && *clientbound == "sync_entity_position", "Clientbound 0x1F should resolve correctly.");
    require(serverbound && *serverbound == "look", "Serverbound 0x1F should resolve correctly.");
}

void test_unknown_packet_identifiers() {
    require(!get_play_packet_name(-1, PacketDirection::ServerToClient), "Negative clientbound packet ID should not resolve.");
    require(!get_play_packet_name(0x86, PacketDirection::ServerToClient), "Out-of-range clientbound packet ID should not resolve.");
    require(!get_play_packet_name(0x42, PacketDirection::ClientToServer), "Out-of-range serverbound packet ID should not resolve.");
}

}

int main() {
    test_clientbound_packet_names();
    test_serverbound_packet_names();
    test_same_identifier_depends_on_direction();
    test_unknown_packet_identifiers();
    return 0;
}
