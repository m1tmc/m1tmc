#include "capture/PlayPacketCaptureWriter.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <istream>

namespace {

using m1tmc::create_play_packet_capture_writer;
using m1tmc::PacketDirection;
using m1tmc::PacketContext;
using m1tmc::ProtocolState;

constexpr PacketContext CLIENTBOUND{772, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{772, ProtocolState::Play, PacketDirection::ClientToServer};
using m1tmc::PlayPacketCaptureError;
using m1tmc::PlayPacketObservation;
using std::byte;
using std::filesystem::path;
using std::ifstream;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_writer_writes_json_lines() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-play-packet-capture-writer-test.jsonl";
    std::filesystem::remove(capture_path);
    auto writer = create_play_packet_capture_writer(capture_path);
    require(writer.has_value(), "Capture writer should open a writable file.");
    const PlayPacketObservation first_observation{CLIENTBOUND, 0x2B, "login", vector<byte>{byte{0x01}}};
    const PlayPacketObservation second_observation{SERVERBOUND, 0x1F, "look", vector<byte>{byte{0x02}, byte{0x03}}};
    require((*writer)->write(first_observation).has_value(), "First capture record should be written.");
    require((*writer)->write(second_observation).has_value(), "Second capture record should be written.");

    ifstream capture_file(capture_path);

    string first_line;
    string second_line;
    string third_line;

    std::getline(capture_file, first_line);
    std::getline(capture_file, second_line);
    std::getline(capture_file, third_line);

    require(!first_line.empty(), "First JSONL record should exist.");
    require(!second_line.empty(), "Second JSONL record should exist.");
    require(third_line.empty(), "Capture should contain exactly two records.");
    require(first_line.find("\"direction\":\"server_to_client\"") != string::npos, "First record should contain its direction.");
    require(second_line.find("\"direction\":\"client_to_server\"") != string::npos, "Second record should contain its direction.");

    std::filesystem::remove(capture_path);
}

void test_writer_rejects_unopenable_path() {
    const path capture_path = std::filesystem::temp_directory_path() / "m1tmc-nonexistent-directory" / "capture.jsonl";
    std::filesystem::remove_all(capture_path.parent_path());
    const auto writer = create_play_packet_capture_writer(capture_path);
    require(!writer.has_value(), "Capture writer should reject an unopenable path.");
    require(writer.error() == PlayPacketCaptureError::OpenFailed, "Unopenable path should report OpenFailed.");
}

}

int main() {
    test_writer_writes_json_lines();
    test_writer_rejects_unopenable_path();
    return 0;
}
