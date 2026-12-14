// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"

namespace m1tmc::test::experiments {

void test_language() {
    boost::asio::io_context context;
    ExperimentRunner runner(context, {}, {});

    const auto run = [&](const string& source) {
        const auto start = runner.run(0, 772, source);
        require(start.contains("started"), start);

        context.restart();
        context.run();
        return runner.snapshot();
    };

    const auto clamped = run(R"(function clamp(value: number, minimum: number, maximum: number) -> number
    if value < minimum
        return minimum
    end
    if value > maximum
        return maximum
    end
    return value
end

let values = [12, 48, 23, 71]
let total = 0
for each value in values
    total = total + clamp(value, 0, 40)
end
show total
)");

    require(clamped.phase == ExperimentPhase::Completed && clamped.shown_values->at(16)->value == 115, "The clamp example must execute through the local runner.");

    const auto structured = run(R"(function summarize(entries: list) -> object
    let total = 0
    for each entry: number in entries
        if entry == 2
            continue
        end
        if entry > 4
            break
        end
        total = total + entry
    end
    return {total: total, data: [bytes("00ff"), {ok: true}]}
end
let total = 77
let report = summarize([1, 2, 3, 5, 4])
while total > 70 limit 5
    total = total - 2
    if total == 73
        continue
    end
    let copy = total
    if copy == 71
        break
    end
end
show {outer: total, sum: report.total, byte: report.data[0][1], ok: report.data[1].ok}
)");

    require(structured.phase == ExperimentPhase::Completed, structured.message);
    const auto& report = structured.shown_values->begin()->second->value;
    require(report["outer"] == 71 && report["sum"] == 4 && report["byte"] == 255 && report["ok"] == true, "Functions and loops must preserve locals, nested values, continue and break.");

    const auto exact = run(R"(let id = integer("9007199254740993")
show id + 2 * 3
show to_string(18446744073709551615)
show -9223372036854775808 < -42 and not false or false
show 9 % 4 == 1 and id != 9007199254740992
show [12, 48]
show bytes("0c30")
show 18446744073709551615 - (3 * 2)
show range(5)
)");
    const auto& shown = *exact.shown_values;

    require(
        shown.at(2)->value.dump() == "9007199254740999" &&
        shown.at(3)->value == "18446744073709551615" &&
        shown.at(4)->value == true &&
        shown.at(5)->value == true &&
        shown.at(6)->type == "list" &&
        shown.at(7)->type == "bytes" &&
        shown.at(8)->value.dump() == "18446744073709551609" &&
        shown.at(9)->value == nlohmann::json::array({0, 1, 2, 3, 4}),
        "Exact integer arithmetic, operator precedence and declared byte and list kinds must survive evaluation."
    );

    const auto copies = run(R"(let original = {nested: [1, 2]}
let changed = put(original, "nested", append(original.nested, 3))
let count = 9
if true
    let count = length(changed.nested)
    show count as number
end
count=count+1
show {outer: count, before: original.nested, after: changed.nested}
)");

    require(copies.phase == ExperimentPhase::Completed, copies.message);
    require(copies.shown_values->at(6)->value == 3, "The branch must see the shadowing local binding.");
    const auto& result = copies.shown_values->at(9)->value;

    require(
        result["outer"] == 10 &&
        result["before"] == nlohmann::json::array({1, 2}) &&
        result["after"] == nlohmann::json::array({1, 2, 3}),
        "Collection updates must return independent values and leave the outer variable in scope."
    );

    for (const auto* invalid : {
        "break",
        "continue",
        "return 3",
        "function bad(x: number) -> string\nreturn x\nend",
        "function bad(x: number) -> number\nif x > 0\nreturn x\nend\nend",
        "function bad() -> number\nreturn bad()\nend",
        "function bad()\ncall bad()\nend",
        "function bad()\nreturn 1\nend",
        "function bad() -> number\nreturn\nend",
        "function print()\nshow 1\nend\nshow [print()]",
        "function print()\nshow 1\nend\nlet n = print()",
        "function value() -> number\nreturn 1\nend\ncall value()",
        "function log(n: number)\nshow n\nend\ncall log(false)",
        "function log()\nshow 1\nend\ncall log() + 1",
        "if true\nlet hidden = 1\nend\nshow hidden",
        "let n = 1\nn = false",
        "missing = 1",
        "let x = {name: 1, name: 2}",
        "let x = 18446744073709551616",
        "let x = range(1025)",
        "for each n in [1]\nshow n"
    }) {
        const auto parsed = parse_experiment_script(string(invalid) + "\nshow 1");
        require(!parsed && parsed.error().starts_with("Line "), invalid);
    }

    const auto overflow = run("let invalid = 18446744073709551615 + 1\nshow invalid");
    require(overflow.phase == ExperimentPhase::Failed && overflow.failure_source_line == 1, "Integer overflow must stop the run at its source line.");

    const auto limited = run("budget 2\nfunction twice(x: number) -> number\nreturn x * 2\nend\nlet n = twice(twice(2))\nshow n");
    require(limited.phase == ExperimentPhase::Failed && limited.message.contains("budget"), "Nested calls must charge the caller's step budget.");
}

void test_resumable_functions() {
    boost::asio::io_context context;
    ExperimentRunner runner(context, {}, {});

    const auto run = [&](const string& program) {
        const auto started = runner.run(0, 772, program);
        require(runner.snapshot().active(), started);
        context.restart();
        context.run();
        return runner.snapshot();
    };

    const auto result = run(R"(function pause(n: number) -> number
    wait 1
    return n
end
function collect(n: number, data: object) -> object
    repeat 5
        n = pause(n + 1)
        let copy = n
        if n == 2
            continue
        end
        if n == 4
            break
        end
        let n = pause(copy)
        data = put(data, "values", append(data.values, n))
    end
    return {last: n, values: data.values}
end
let n = 99
let data = {values: []}
let report = collect(0, data)
show {outer: n, original: data.values, report: report}
show pause(9007199254740993) + pause(pause(2)) * pause(3)
show true or pause(1 / 0) > 0
show false and [1][2] == 1
)");

    require(result.phase == ExperimentPhase::Completed, result.message);
    const auto& shown = *result.shown_values;
    const auto& report = shown.begin()->second->value;

    require(
        report.at("outer") == 99 &&
        report.at("original").empty() &&
        report.at("report").at("last") == 4 &&
        report.at("report").at("values") == nlohmann::json::array({1, 3}),
        "Suspension must preserve parameters, local shadowing, loop control and value copies."
    );
    require(shown.at(24)->value == 9007199254740999ULL, "Nested calls must compose without rounding.");
    require(shown.at(25)->value == true && shown.at(26)->value == false, "Skipped boolean operands must never run.");
    require(!parse_experiment_script("show true or 42"), "Validation still checks skipped operands.");

    const auto inside = run("function report() -> number\nrepeat 2\nwait 1\nshow 7\nreturn 1\nend\nend\nlet value = report()");
    require(inside.phase == ExperimentPhase::Completed && inside.shown_values->at(4)->value == 7, "A called function can produce the only output and return from the first repeat iteration.");

    const auto ordered = run(R"(function report(n: number)
    if n < 0
        return
    end
    wait 1
    show n
end
function delayed(n: number) -> number
    wait 1
    call report(n)
    return n + 1
end
function finish()
    call report(delayed(9007199254740993))
    call report(-1)
end
call finish()
show 42
)");
    require(
        ordered.phase == ExperimentPhase::Completed &&
        ordered.shown_values->size() == 2 &&
        ordered.shown_values->at(6)->value == 9007199254740994ULL &&
        ordered.shown_values->at(18)->value == 42 &&
        ordered.step_visits.front() == 1,
        "A no-result call must suspend, finish or exit early and continue its caller exactly once."
    );

    const auto nested = run(R"(let sum = 0
for each x in [2, 3] limit 2
    for each x in [4, 5] limit 2
        sum = sum + x + index(x)
    end
    sum = sum + x
end
show sum
)");
    require(nested.phase == ExperimentPhase::Completed && nested.shown_values->at(8)->value == 25, "Inner iterations must restore the outer item and index.");

    const auto modern = run("repeat 3\nshow 7\nend\nshow 1 / 0\nshow 2");
    require(
        modern.phase == ExperimentPhase::Failed &&
        modern.failure_source_line == 4 &&
        modern.step_visits.at(1) == 3 &&
        modern.shown_values->size() == 2 &&
        !modern.shown_values->at(4)->error.empty(),
        "A trailing show must execute once at its own line and fail before later statements."
    );

    const auto repeated = run(R"(let n = 0
repeat 2
    n = n + 1
end
show n
)");
    require(repeated.phase == ExperimentPhase::Completed && repeated.shown_values->at(5)->value == 2, "Repeat must update the outer binding before Show.");

    for (const auto* obsolete : {
        "repeat 2\nshow 1\nendrepeat",
        "if true\nshow 1\nendif",
        "for each n in [1]\nshow n\nendfor",
        "while false\nshow 1\nendwhile",
        "let n = 1\nlet n = 2\nshow n",
        "initialize n: number = 1\nshow n",
        "store n number 1\nshow n",
        "show-any number 1",
        "event-packet packet\nshow packet",
        "event-region event {}\nshow event",
        R"(network-delay {"c2s":5})",
        R"(intercept c2s 52 1000 {"input":"p","decision":"drop"})"
    }) {
        require(!parse_experiment_script(obsolete), "Retired syntax must be rejected before execution.");
    }

    const auto timer = run(R"(function even(n: number) -> boolean
    return n % 2 == 0
end
function later(n: number) -> number
    wait 1
    return n + 1
end
every 10ms limit 1 when even(event.intervalMs)
    show later(event.intervalMs)
end
)");
    require(timer.handlers.front().invoked == 1 && timer.shown_values->at(9)->value == 11, "Pure filters and suspended handlers must share one invocation budget.");

    const string effect = "function effect() -> number\nwait 1\nreturn 1\nend\nfunction wrapper() -> number\nreturn effect()\nend\n";
    require(!parse_experiment_script(effect + "every 1s when true or wrapper() == 1\nshow 1\nend"), "Nested effects in filters must fail even in a short-circuited branch.");
    require(!parse_experiment_script(effect + "on entity position target wrapper()\nshow event\nend"), "Target selection cannot suspend for effects.");

    const string live = "function live() -> number\nsend c2s 52 0000\nreturn 1\nend\n";
    const auto unused = parse_experiment_script(live + "show 1");
    require(unused && !experiment_requires_session(*unused) && !unused->sends, "Uncalled packet operations must not bind a local calculation.");
    require(!parse_experiment_script(live + "on packet any in login\nshow live()\nend"), "Packet operations in a function still require Play.");
    require(!parse_experiment_script(live + "repeat 16\nshow [live(), live(), live(), live(), live()]\nend"), "Calls in loops share the packet ceiling.");
    require(!parse_experiment_script("function slow() -> boolean\nwait 10000\nreturn true\nend\nwhile slow() limit 6\nshow 1\nend"), "Every condition visit must count toward the time ceiling.");

    const auto offline = parse_experiment_script(effect + "on packet any\nshow wrapper()\nend");
    require(offline && !ExperimentRunner::validate_recorded(*offline), "Offline replay cannot hide a wait in a nested function.");

    auto items = nlohmann::json::array();

    for (size_t i = 0; i < 90; ++i) {
        items.push_back(string(4096, 'x'));
    }

    const string bounded = "input items list\nfunction count(entries: list) -> number\nwait 1\nreturn length(entries)\nend\nshow [items, count(items)]";
    const auto accepted = runner.run(0, 772, bounded, nullptr, {}, {{"items", items}});
    require(runner.snapshot().active(), accepted);
    context.restart();
    context.run();

    require(runner.phase() == ExperimentPhase::Failed && runner.snapshot().message.contains("1 MiB"), "Inputs, completed operands and suspended function parameters share the retained value budget.");

    const auto started = runner.run(0, 772, "function later() -> number\nwait 10000\nreturn 1\nend\nshow later()");
    require(runner.snapshot().active(), started);
    context.restart();
    context.poll();
    require(runner.snapshot().active_source_line == 2, "The active line must identify the suspended function body.");
    runner.stop();

    const auto fresh = run("show 42");
    require(fresh.phase == ExperimentPhase::Completed && fresh.shown_values->size() == 1 && fresh.shown_values->at(1)->value == 42, "Cancellation must discard every caller and ignore stale continuations.");
}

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
    const auto legacy = parse_experiment_script("javascript result {}\nshow result");
    require(!legacy && legacy.error().contains("rewrite"), "Retired calls must explain how to migrate before any execution.");

    require(!parse_experiment_script(string(65537, ' ')), "Script bytes must be bounded.");
    require(!parse_experiment_script("send c2s 1 " + string(8192, '0')), "Line length must be bounded.");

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
    const auto implicit_version = parse_experiment_script("send c2s 52 0000");
    const auto explicit_version = parse_experiment_script("protocol   772\nsend c2s 52 0000");

    require(
        implicit_version &&
        explicit_version &&
        implicit_version->protocol_version == 772 &&
        explicit_version->protocol_version == 772,
        "Default and explicit protocol versions must retain a concrete validated protocol."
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
        }, {}, {}, m1tmc::test::experiments::play_session);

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
        test_language();
        test_resumable_functions();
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
        test_event_cooldown();
        test_event_programs();
        test_function_packets();
        test_entity_programs();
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
