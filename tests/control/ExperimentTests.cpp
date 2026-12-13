// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"

namespace m1tmc::test::experiments {

void test_parser() {
    const auto parsed = parse_experiment_script("\n send c2s 0x34 0005\r\nwait 25\nsend s2c 0x0a 0300\n");

    require(
        parsed &&
        parsed->sends == 2 &&
        parsed->duration_ms == 225 &&
        parsed->steps[0].line == 2,
        "Scripts must preserve line numbers and account for send spacing."
    );

    for (const auto& invalid : {
        "",
        "wait 1",
        "wait 0\nsend c2s 1 -",
        "wait 10001\nsend c2s 1 -",
        "send c2s 0x34 0009",
        "sessions",
        "send c2s 0x34 0000\nexec echo test",
        "send 2 c2s 0x34 0000",
        "send c2s 1 -\nwait 1 extra"
    }) {
        require(!parse_experiment_script(invalid), "Invalid scripts must fail before execution.");
    }

    string sends;

    for (int index = 0; index < 65; ++index) {
        sends += "send c2s 0xc -\n";
    }

    require(!parse_experiment_script(sends), "Send count must be bounded.");

    string steps = "send c2s 0xc -\n";

    for (int index = 0; index < 256; ++index) {
        steps += "wait 1\n";
    }

    require(!parse_experiment_script(steps), "Step count must be bounded.");
    require(!parse_experiment_script("send c2s 0xc -\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000"), "Total scheduled duration must include send spacing.");
    require(!parse_experiment_script(string(65537, ' ')), "Script bytes must be bounded.");
    require(!parse_experiment_script("send c2s 1 " + string(8192, '0')), "Line length must be bounded.");

    const string call = "javascript result {\"function\":\"inputs => ({value: inputs.n + 1})\",\"inputs\":{\"n\":\"2\"},\"output\":\"value\"}\n";
    const auto mixed = parse_experiment_script(call + "set-value missing slotId result\nsend c2s 0x34 0000");

    require(!mixed, "JavaScript variables must not bypass existing packet-template checks.");

    const auto numeric = parse_experiment_script(call + "packet slot c2s 0x34 0000\nset-value slot slotId result\nsend slot");

    require(
        numeric &&
        numeric->steps.front().action == m1tmc::ExperimentAction::JavaScript &&
        numeric->steps.front().javascript->inputs.at("n").expression.at("numeric") == "2" &&
        numeric->duration_ms == m1tmc::SCRIPT_JAVASCRIPT_TIMEOUT_MS + m1tmc::SCRIPT_SEND_SPACING_MS,
        "JavaScript calls must bind declared inputs and outputs and contribute their finite timeout budget without executing."
    );
    require(!parse_experiment_script(call + call + "send c2s 0x34 0000"), "Duplicate call variables and expanded repeated calls must fail before execution.");
    require(!parse_experiment_script("javascript result {\"function\":\"() => ({value: 1})\",\"inputs\":{\"n\":\"missing\"},\"output\":\"value\"}\nsend c2s 0x34 0000"), "Uninitialized JavaScript inputs must fail before execution.");
}

void test_templates() {
    const auto script = parse_experiment_script("packet slot c2s 0x34 0000\nset slot slotId=5\nsend slot\nwait 1\nset slot slotId=0\nsend slot\n");

    require(
        script &&
        script->steps.size() == 6 &&
        script->sends == 2,
        "Template declarations and edits must retain their runtime order."
    );
    require(script->steps[2].packet.payload[1] == std::byte{5} && script->steps[5].packet.payload[1] == std::byte{0}, "Each send must retain its own template snapshot.");
    require(script->steps[2].line == 3 && script->steps[5].line == 6, "Compiled sends must retain source line numbers.");

    const auto text = parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"hello = world\"\nsend title");

    require(
        text &&
        text->steps[2].packet.payload[0] == std::byte{13} &&
        text->steps[2].packet.payload.size() == 14,
        "String expressions must retain spaces and equals signs and rebuild lengths."
    );

    const auto nbt = parse_experiment_script("packet message s2c 0x1c 08000161\nset message reason.value=\"\\u0000\"\nsend message");

    require(nbt && nbt->steps[2].packet.payload == std::vector<std::byte>{std::byte{8}, std::byte{0}, std::byte{2}, std::byte{0xc0}, std::byte{0x80}}, "Templates must reuse validated NBT field encoders.");

    for (const auto& invalid : {
        "send missing",
        "set missing slotId=5",
        "packet slot c2s 0x34 0000\npacket slot c2s 0x34 0001\nsend slot",
        "packet 1bad c2s 0x34 0000\nsend 1bad",
        "packet c2s c2s 0x34 0000\nsend c2s",
        "packet slot c2s 0x34 0000\nset slot slotId=9\nsend slot",
        "packet slot c2s 0x34 0000\nsend slot\nset slot absent=1",
        "packet opaque c2s 0x7fff 00\nset opaque x=2\nsend opaque",
        "packet slot c2s 0x34 0000"
    }) {
        require(!parse_experiment_script(invalid), "Invalid template operations must reject the entire script.");
    }

    require(!parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"" + string(5000, 'x') + "\"\nsend title"), "Edits must preserve the 4 KiB script packet limit.");

    string many;

    for (int index = 0; index < 33; ++index) {
        many += "packet p" + std::to_string(index) + " c2s 0xc -\n";
    }

    many += "send p0";

    require(!parse_experiment_script(many), "Template count must be bounded.");

    string large;
    string unicode;

    for (int index = 0; index < 600; ++index) {
        unicode += "\xf0\x9f\x98\x80";
    }

    for (int index = 0; index < 19; ++index) {
        large += "packet p" + std::to_string(index) + " s2c 0x1c 080000\nset p" + std::to_string(index) + " reason.value=\"" + unicode + "\"\n";
    }

    large += "send p0";
    const auto oversized = parse_experiment_script(large);

    require(
        large.size() < 65536 &&
        !oversized &&
        oversized.error().contains("Template payloads"),
        "Aggregate template bytes must be bounded even when NBT encoding expands Unicode."
    );
}

void test_await_parser() {
    const auto script = parse_experiment_script("await c2s 0x34 100 slotId=5\nsend c2s 0x34 0000");

    require(
        script &&
        script->duration_ms == 200 &&
        script->steps[0].await_ms == 100 &&
        script->steps[0].condition == "slotId=5",
        "Await must preserve filters and budget its maximum timeout."
    );
    require(parse_experiment_script("await s2c 0x7fff 1\nsend c2s 0xc -").has_value(), "Opaque packet IDs must support unconditional waits.");

    for (const auto& invalid : {
        "await c2s 52 0",
        "await c2s 52 10001",
        "await c2s 52",
        "await bad 52 1",
        "await c2s bad 1",
        "await c2s 52 1 slotId",
        "await c2s 52 1 slotId="
    }) {
        require(!parse_experiment_script(string(invalid) + "\nsend c2s 0xc -"), "Invalid await syntax must fail.");
    }

    require(!parse_experiment_script("await c2s 52 10000\n" "await c2s 52 10000\n" "await c2s 52 10000\n" "await c2s 52 10000\n" "wait 10000\n" "wait 10000\n" "send c2s 0xc -"), "Timeouts and waits must share the duration limit.");
}

void test_protocol_binding() {
    const auto legacy = parse_experiment_script("send c2s 52 0000");
    const auto explicit_version = parse_experiment_script("protocol   772\nsend c2s 52 0000");

    require(
        legacy &&
        explicit_version &&
        legacy->protocol_version == 772 &&
        explicit_version->protocol_version == 772,
        "Legacy and explicit scripts must retain a concrete validated protocol."
    );

    for (const auto source : {
        "protocol 999999\nsend c2s 52 0000",
        "protocol -1\nsend c2s 52 0000",
        "protocol 772 extra\nsend c2s 52 0000",
        "protocol 772\nprotocol 772\nsend c2s 52 0000",
        "send c2s 52 0000\nprotocol 772"
    }) {
        require(!parse_experiment_script(source), "Unsupported, ambiguous, duplicate and late protocol declarations must fail before execution.");
    }

    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> {
        return ++sends;
    },
        [](const string&) {
        });

    require(runner.run(1, m1tmc::test::UNREGISTERED_PROTOCOL, "protocol 772\nsend c2s 52 0000").contains("supported protocol"), "An unsupported actual session must be rejected before scheduling any steps.");

    context.run();

    require(sends == 0 && runner.status().contains("idle"), "A rejected protocol binding must leave the runner and wire untouched.");
    require(runner.run(1, 772, "protocol 772\nsend c2s 52 0000").contains("started"), "A matching protocol declaration must permit execution.");

    context.restart();
    context.run();

    require(sends == 1 && runner.status().contains("completed"), "A bound script must complete through the normal send path.");
}

}

int main() {
    using namespace m1tmc::test::experiments;

    return m1tmc::test::run([&] {
        test_packet_capture_parser();
        test_packet_capture_snapshot();
        test_packet_capture_multiple_matches();
        test_packet_capture_edit_and_limits();
        test_buffer_run();
        test_parser();
        test_local_execution();
        test_replacement_identity_deadline_and_framing();
        test_replacement_permission_isolation();
        test_conditional_one_shot_replacement();
        test_continuous_drop_across_protocols_and_directions();
        test_calculated_field_replacement_fails_open();
        test_registry_field_replacement_with_compression();
        test_typed_replacement_assignments_are_atomic();
        test_raw_replacement_bounds_and_validation();
        test_replacement_runner();
        test_inline_replacement_completion();
        test_completion_from_previous_step();
        test_restart_from_send_callback();
        test_session_closure_cancels_pending_steps();
        test_restart_from_output_callback();
        test_destroy_from_send_callback();
        test_conditions_and_repeat_parser();
        test_branch_execution();
        test_branch_await();
        test_values();
        test_variable_scripts();
        test_await_parser();
        test_await_matching();
        test_await_timeout_and_stop();
        test_packet_input_values();
        test_native_inputs();
        test_packet_event_state();
        test_handshake_packet_handlers();
        test_owned_login_packet_handlers();
        test_configuration_packet_handlers();
        test_structured_state();
        test_collection_iteration();
        test_conditional_iteration();
        test_templates();
        test_runner();
        test_protocol_binding();
        test_stop_restart_and_rejection();

        return 0;
    });
}
