// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "control/ProgramRunner.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <chrono>
#include <fstream>

namespace m1tmc::test::programs {

using m1tmc::ProgramRunner;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::parse_program;
using m1tmc::ReplacementCompletion;
using std::expected;
using std::string;
using std::string_view;
using std::uint64_t;

inline SessionSnapshot play_session(uint64_t number) {
    return {number, ProtocolState::Play, 772, true, true};
}

struct ScriptFileFixture {
    string source;
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("m1tmc-experiment-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".m1t");

    ~ScriptFileFixture() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    void write(string_view content) {
        source = content;
        std::ofstream output(path);
        output << content;
    }
};

inline PlayPacketEvent slot_event() {
    m1tmc::PlayPacketEvent event;
    event.origin = PlayPacketOrigin::Received;
    event.protocol_generation = 0;
    event.sequence = 123;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    event.original.identifier = 52;
    event.original.payload = {std::byte{0}, std::byte{5}};

    return event;
}

void test_parser();
void test_local_execution();
void test_event_cooldown();
void test_event_programs();
void test_function_packets();
void test_entity_programs();
void test_packet_event_state();
void test_handshake_packet_handlers();
void test_owned_login_packet_handlers();
void test_configuration_packet_handlers();
void test_native_inputs();
void test_conditional_iteration();
void test_collection_iteration();
void test_structured_state();
void test_packet_input_values();
void test_templates();
void test_await_parser();
void test_await_matching();
void test_await_timeout_and_stop();
void test_values();
void test_variable_scripts();
void test_conditions_and_repeat_parser();
void test_branch_execution();
void test_branch_await();
void test_replacement_identity_deadline_and_framing();
void test_replacement_permission_isolation();
void test_conditional_one_shot_replacement();
void test_continuous_drop_across_protocols_and_directions();
void test_calculated_field_replacement_fails_open();
void test_registry_field_replacement_with_compression();
void test_typed_replacement_assignments_are_atomic();
void test_raw_replacement_bounds_and_validation();
void test_replacement_runner();
void test_inline_replacement_completion();
void test_completion_from_previous_step();
void test_packet_capture_parser();
void test_packet_capture_snapshot();
void test_capture_wide_integer();
void test_packet_capture_multiple_matches();
void test_packet_capture_edit_and_limits();
void test_buffer_run();
void test_protocol_binding();
void test_runner();
void test_stop_restart_and_rejection();
void test_restart_from_send_callback();
void test_session_closure_cancels_pending_steps();
void test_restart_from_output_callback();
void test_destroy_from_send_callback();

}
