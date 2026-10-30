// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "app/PacketLogging.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};
using m1tmc::PlayLogMode;
using m1tmc::should_log_play_packet;
using std::string;

void test_login_logs_are_metadata_only() {
    m1tmc::PlayPacketEventSource source;
    const auto event =
        source.make_received_event({127, {std::byte{0x41}, std::byte{0x42}, std::byte{0x43}}}, {772, ProtocolState::Login, PacketDirection::ServerToClient});
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());
    m1tmc::log_play_packet_event(event, PlayLogMode::All);
    std::cout.rdbuf(previous);
    require(output.str().find("LOGIN packet") != string::npos && output.str().find("3 bytes") != string::npos && output.str().find("Hex:") == string::npos &&
            output.str().find("41 42 43") == string::npos,
        "Automatic Login event logs must retain useful metadata without dumping raw authentication-related bytes.");
}

void test_all_mode_logs_everything() {
    require(should_log_play_packet(0x2E, CLIENTBOUND, PlayLogMode::All), "All mode should log noisy packets.");
    require(should_log_play_packet(0x7FFFFFFF, CLIENTBOUND, PlayLogMode::All), "All mode should log unknown packets.");
}

void test_none_mode_logs_no_generic_packets() {
    require(!should_log_play_packet(0x2B, CLIENTBOUND, PlayLogMode::None), "None mode should suppress generic Play packets.");
    require(!should_log_play_packet(0x7FFFFFFF, CLIENTBOUND, PlayLogMode::None), "None mode should suppress unknown generic Play packets.");
}

void test_important_mode_suppresses_noisy_packets() {
    require(!should_log_play_packet(0x27, CLIENTBOUND, PlayLogMode::Important), "Important mode should suppress chunk packets.");
    require(!should_log_play_packet(0x2E, CLIENTBOUND, PlayLogMode::Important), "Important mode should suppress relative entity movement.");
    require(!should_log_play_packet(0x1F, CLIENTBOUND, PlayLogMode::Important), "Important mode should suppress entity position synchronization.");
    require(!should_log_play_packet(0x0C, SERVERBOUND, PlayLogMode::Important), "Important mode should suppress Tick End packets.");
    require(!should_log_play_packet(0x1D, SERVERBOUND, PlayLogMode::Important), "Important mode should suppress player position packets.");
    require(!should_log_play_packet(0x1F, SERVERBOUND, PlayLogMode::Important), "Important mode should suppress player look packets.");
    require(!should_log_play_packet(0x00, CLIENTBOUND, PlayLogMode::Important), "Important mode should suppress bundle delimiters.");
    require(!should_log_play_packet(0x6A, CLIENTBOUND, PlayLogMode::Important), "Important mode should suppress regular time updates.");
}

void test_important_mode_keeps_useful_packets() {
    require(should_log_play_packet(0x18, CLIENTBOUND, PlayLogMode::Important), "Important mode should retain custom payload packets.");
    require(should_log_play_packet(0x1C, CLIENTBOUND, PlayLogMode::Important), "Important mode should retain disconnect packets.");
}

void test_important_mode_keeps_unknown_packets() {
    require(should_log_play_packet(0x7FFFFFFF, CLIENTBOUND, PlayLogMode::Important), "Important mode should retain unknown packets.");
}

}

int main() {
    test_login_logs_are_metadata_only();
    test_all_mode_logs_everything();
    test_none_mode_logs_no_generic_packets();
    test_important_mode_suppresses_noisy_packets();
    test_important_mode_keeps_useful_packets();
    test_important_mode_keeps_unknown_packets();
    return 0;
}
