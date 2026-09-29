#include "protocol/play/PlayPacketLogging.hpp"

#include <stdexcept>
#include <string>

namespace {

using m1tmc::PacketDirection;
using m1tmc::PlayLogMode;
using m1tmc::should_log_play_packet;
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_all_mode_logs_everything() {
    require(
        should_log_play_packet(0x2E, PacketDirection::ServerToClient, PlayLogMode::All),
        "All mode should log noisy packets."
    );

    require(
        should_log_play_packet(0x7FFFFFFF, PacketDirection::ServerToClient, PlayLogMode::All),
        "All mode should log unknown packets."
    );
}

void test_none_mode_logs_no_generic_packets() {
    require(
        !should_log_play_packet(0x2B, PacketDirection::ServerToClient, PlayLogMode::None),
        "None mode should suppress generic Play packets."
    );

    require(
        !should_log_play_packet(0x7FFFFFFF, PacketDirection::ServerToClient, PlayLogMode::None),
        "None mode should suppress unknown generic Play packets."
    );
}

void test_important_mode_suppresses_noisy_packets() {
    require(
        !should_log_play_packet(0x27, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should suppress chunk packets."
    );

    require(
        !should_log_play_packet(0x2E, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should suppress relative entity movement."
    );

    require(
        !should_log_play_packet(0x1F, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should suppress entity position synchronization."
    );

    require(
        !should_log_play_packet(0x0C, PacketDirection::ClientToServer, PlayLogMode::Important),
        "Important mode should suppress Tick End packets."
    );

    require(
        !should_log_play_packet(0x1D, PacketDirection::ClientToServer, PlayLogMode::Important),
        "Important mode should suppress player position packets."
    );

    require(
        !should_log_play_packet(0x1F, PacketDirection::ClientToServer, PlayLogMode::Important),
        "Important mode should suppress player look packets."
    );

    require(
        !should_log_play_packet(0x00, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should suppress bundle delimiters."
    );

    require(
        !should_log_play_packet(0x6A, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should suppress regular time updates."
    );
}

void test_important_mode_keeps_useful_packets() {
    require(
        should_log_play_packet(0x18, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should retain custom payload packets."
    );

    require(
        should_log_play_packet(0x1C, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should retain disconnect packets."
    );
}

void test_important_mode_keeps_unknown_packets() {
    require(
        should_log_play_packet(0x7FFFFFFF, PacketDirection::ServerToClient, PlayLogMode::Important),
        "Important mode should retain unknown packets."
    );
}

}

int main() {
    test_all_mode_logs_everything();
    test_none_mode_logs_no_generic_packets();
    test_important_mode_suppresses_noisy_packets();
    test_important_mode_keeps_useful_packets();
    test_important_mode_keeps_unknown_packets();
    return 0;
}
