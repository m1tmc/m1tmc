// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "app/PacketLogging.hpp"
#include "app/ConnectionService.hpp"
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

    require(
        output.str().find("LOGIN packet") != string::npos &&
        output.str().find("3 bytes") != string::npos &&
        output.str().find("Hex:") == string::npos &&
        output.str().find("41 42 43") == string::npos,
        "Automatic Login event logs must retain useful metadata without dumping raw authentication-related bytes."
    );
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

void test_operational_events_ignore_packet_verbosity() {
    m1tmc::PlayPacketEventSource source;
    auto failure = source.make_delivery_event(7, CLIENTBOUND, 1, false, "Socket closed");
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());
    m1tmc::log_play_packet_event(failure, PlayLogMode::None);
    auto invalid = source.make_received_event({0, {}}, CLIENTBOUND);
    invalid.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
    m1tmc::log_play_packet_event(invalid, PlayLogMode::None);
    auto held = source.make_interception_event(CLIENTBOUND, 1, 8, "timeout_forward", 2, 64);
    m1tmc::log_play_packet_event(held, PlayLogMode::None);
    std::cout.rdbuf(previous);

    require(
        output.str().contains("[ERROR] [Forwarding]") &&
        output.str().contains("Socket closed") &&
        output.str().contains("[WARN] [Protocol]") &&
        output.str().contains("[INFO] [Interception]") &&
        output.str().contains("timeout_forward"),
        "Delivery failures, validation warnings and interception outcomes must survive no-packet verbosity with explicit severity."
    );
}

void test_filtered_hot_path_and_packet_details() {
    m1tmc::PlayPacketEvent event;
    event.session_id = "logging-test";
    event.sequence = 42;
    event.original = {CLIENTBOUND, 0x27, "map_chunk", std::vector<std::byte>(4096, std::byte{0x41})};
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());

    for (int index = 0; index < 100000; ++index) {
        m1tmc::log_play_packet_event(event, PlayLogMode::Important);
    }

    const bool filtered = output.str().empty();
    m1tmc::log_play_packet_event(event, PlayLogMode::All);
    std::cout.rdbuf(previous);

    require(filtered, "High-volume chunk logging must be rejected before producing output.");
    require(
        output.str().contains("map_chunk") &&
        output.str().contains("Hex: 41 41") &&
        output.str().contains("sequence=42") &&
        output.str().contains("session=logging-test"),
        "Deliberate all-packet logging must retain packet identity, provenance and bounded hex details."
    );
    require(!should_log_play_packet(0x7FFFFFFF, {772, ProtocolState::Configuration, PacketDirection::ServerToClient}, PlayLogMode::Important), "Important logs must not flood with unclassified configuration registry packets.");
}

void test_experiment_failures_have_operational_severity() {
    m1tmc::ProxyOptions options;
    options.play_log = PlayLogMode::None;
    m1tmc::ConnectionService service(options);
    std::ostringstream output;
    auto* previous = std::cout.rdbuf(output.rdbuf());
    const auto accepted = service.start_script(0, "protocol 772\nstore result number {\"operation\":\"divide\",\"inputs\":[1,0]}\nshow-any number 1\n");
    service.io_context().run_for(std::chrono::milliseconds(30));
    std::cout.rdbuf(previous);

    require(accepted.has_value(), "The local failure fixture must be accepted: " + (accepted ? string{} : accepted.error()));
    require(service.script_snapshot().phase == m1tmc::ExperimentPhase::Failed, "The local fixture must fail during execution: " + output.str());
    require(output.str().contains("[ERROR] [Experiment]"), "Local experiment failures must reach operational logs with error severity even when packet logging is disabled: " + output.str());
}

}

int main() {
    test_experiment_failures_have_operational_severity();
    test_operational_events_ignore_packet_verbosity();
    test_filtered_hot_path_and_packet_details();
    test_login_logs_are_metadata_only();
    test_all_mode_logs_everything();
    test_none_mode_logs_no_generic_packets();
    test_important_mode_suppresses_noisy_packets();
    test_important_mode_keeps_useful_packets();
    test_important_mode_keeps_unknown_packets();

    return 0;
}
