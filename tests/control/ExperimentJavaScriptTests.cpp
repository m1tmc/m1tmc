// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"

#include <cstdio>

namespace {

using m1tmc::ExecutionPermission;
using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::test::require;
using std::string;
using std::uint64_t;
using std::chrono::milliseconds;

string javascript_command(const string& name, const string& function) {
    const nlohmann::json definition{{"function", function}, {"inputs", {{"n", "2"}}}, {"output", "value"}};

    return "javascript " + name + " " + definition.dump() + "\n";
}

struct JavaScriptFixture {
    boost::asio::io_context context;
    SessionSnapshot binding{7, ProtocolState::Play, 772, true, true};
    ExecutionPermission permission = std::make_shared<std::atomic<bool>>(true);
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner;

    JavaScriptFixture()
        : runner(
              context,
              [this](auto session, const auto& packet, auto direction) -> std::expected<uint64_t, string> {
                  require(session == binding.number && direction == PacketDirection::ClientToServer, "JavaScript continuation must retain its selected session and packet direction.");

                  sent.push_back(packet);

                  return sent.size();
              },
              {}, {}, {},
              [this](auto number) -> std::optional<SessionSnapshot> {
                  if (number != binding.number) {
                      return {};
                  }

                  return binding;
              }) {
        binding.identity = "javascript-origin";
        binding.protocol_generation = 3;
    }

    template <class Predicate>
    void wait_for(Predicate ready, const string& failure) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        context.restart();

        while (!ready() && std::chrono::steady_clock::now() < deadline) {
            context.run_one_for(milliseconds(10));
        }

        require(ready(), failure);
    }

    void start(const string& source) {
        const auto result = runner.run(binding.number, *binding.protocol, source, nullptr, permission);

        require(result.contains("started"), "The JavaScript execution fixture must start: " + result);
    }

    void wait_for_pending_call() {
        wait_for([&] {
            return runner.snapshot().message.contains("waiting for JavaScript");
        },
            "The runner must reach an actual pending QuickJS invocation before testing its lifecycle.");
    }

    void finish() {
        wait_for([&] {
            return !runner.snapshot().active();
        },
            "The runner must reach a terminal state within the bounded host deadline.");
    }
};

void check_event_calls() {
    JavaScriptFixture fixture;
    fixture.start(R"script(state n = 0
every 20ms limit 2
    javascript inc (value: number = n) -> (next: number) using "x => ({next: x.value + 1})"
    n = inc.next
    packet slot c2s 52 0000
    set-value slot slotId n
    send slot
end
)script");
    fixture.finish();
    const auto result = fixture.runner.snapshot();

    require(
        result.phase == ExperimentPhase::Completed &&
        result.queued == 2 &&
        result.unconfirmed == 2 &&
        result.session_values->at("state:n").at("value") == 2 &&
        fixture.sent[0].payload.back() == std::byte{1} &&
        fixture.sent[1].payload.back() == std::byte{2},
        "Repeated typed calls must use committed state and queue distinct serialized packets."
    );
}

void check_typed_local_calls() {
    const string source = R"script(protocol 772
javascript split {"function":"x => ({data: x.record, ok: true, items: [2,3], raw: [0,255]})","inputs":{"record":{"type":"object","value":{"object":{"label":"sum","nested":{"n":5}}}}},"outputs":{"data":"object","ok":"boolean","items":"list","raw":"bytes"}}
store name string {"get":"/label","type":"string","input":{"call":"split","output":"data"}}
store answer number 0
if-input {"call":"split","output":"ok"}
store answer number {"operation":"add","inputs":[{"get":"/nested/n","type":"number","input":{"call":"split","output":"data"}},1]}
endif
javascript finish {"function":"async x => ({message: x.name + x.n, count: x.list.length, byte: x.raw[1]})","inputs":{"name":{"type":"string","value":{"state":"name","type":"string"}},"n":{"type":"number","value":{"state":"answer","type":"number"}},"list":{"type":"list","value":{"call":"split","output":"items"}},"raw":{"type":"bytes","value":{"call":"split","output":"raw"}}},"outputs":{"message":"string","count":"number","byte":"number"}}
show-any string {"call":"finish","output":"message"}
)script";

    JavaScriptFixture fixture;
    const auto parsed = m1tmc::parse_experiment_script(source);

    require(parsed && !m1tmc::experiment_requires_session(*parsed), parsed ? "Typed calls must be local." : parsed.error());
    require(!fixture.runner.snapshot().run_id, "Parsing a program must not invoke its functions.");

    const auto started = fixture.runner.run(0, 772, source);
    require(started.contains("started"), started);
    fixture.wait_for_pending_call();
    const auto pending = fixture.runner.snapshot();

    fixture.finish();
    const auto result = fixture.runner.snapshot();

    require(
        result.phase == ExperimentPhase::Completed &&
        result.result_values &&
        result.result_values->at("state:answer").at("value") == 6 &&
        result.result_values->at("call:finish") == nlohmann::json{{"message", "sum6"}, {"count", 2}, {"byte", 255}} &&
        result.shown_values->at(9)->value == "sum6" &&
        fixture.sent.empty(),
        "Typed outputs must feed conditions, variables, native operations and later calls: " + result.message
    );

    require(pending.trace && pending.trace->entries.size() == 1, "Later output must not mutate the accepted argument snapshot.");
}

void check_native_equivalence() {
    JavaScriptFixture fixture;
    const string source = R"script(function analyze(entries: list, raw: bytes) -> object
    let selected = []
    for each n: number in entries
        if n > 0
            selected = append(selected, n * 2)
        end
    end
    wait 1
    let ordered = sort(selected)
    return {
        label: join(split("slot:value", ":"), "-"),
        samples: ordered,
        total: sum(ordered),
        raw: slice(raw, 1, 2)
    }
end
let items = [3, -1, 2, 3]
let raw = bytes("ff00fe")
javascript reference (items: list = items, raw: bytes = raw) -> (report: object) using "async x => { await m1tmc.delay(0); const samples = x.items.filter(n => n > 0).map(n => n * 2).sort((a,b) => a-b); return {report: {label: 'slot:value'.split(':').join('-'), samples, total: samples.reduce((a,b) => a+b, 0), raw: Array.from(x.raw.slice(1))}}; }"
show reference.report
show analyze(items, raw)
)script";

    const auto started = fixture.runner.run(0, 772, source);
    require(started.contains("started"), started);
    fixture.finish();

    const auto result = fixture.runner.snapshot();
    require(result.phase == ExperimentPhase::Completed && result.shown_values && result.shown_values->size() == 2, result.message);

    const auto& reference = result.shown_values->begin()->second->value;
    const auto& native = result.shown_values->rbegin()->second->value;

    require(
        native == reference &&
        native == nlohmann::json{{"label", "slot-value"}, {"samples", {4, 6, 6}}, {"total", 16}, {"raw", {0, 254}}},
        "The native function and the isolated JavaScript call must agree on structured output."
    );
}

void check_readable_calls() {
    JavaScriptFixture fixture;
    const string source = R"script(function twice(x: number) -> number
    return x * 2
end
javascript calculate (data: object = {value: twice(20)}, raw: bytes = bytes("0002")) -> (result: number, ok: boolean) using "x => ({result: x.data.value + x.raw[1], ok: true})"
show calculate.result
show calculate.ok
)script";
    const auto started = fixture.runner.run(0, 772, source);
    require(started.contains("started"), started);
    fixture.finish();

    const auto result = fixture.runner.snapshot();

    require(
        result.phase == ExperimentPhase::Completed &&
        result.shown_values->at(5)->value == 42 &&
        result.shown_values->at(6)->value == true &&
        fixture.sent.empty(),
        "Native calls, bytes, structured arguments and named JavaScript results must share execution."
    );

    JavaScriptFixture unsafe;
    const auto refused = unsafe.runner.run(0, 772, R"script(javascript check (value: object = {ids: [9007199254740993]}) -> (ok: boolean) using "x => ({ok:true})")script");
    require(refused.contains("started"), refused);
    unsafe.finish();

    require(unsafe.runner.snapshot().phase == ExperimentPhase::Failed && unsafe.runner.status().contains("exact numeric range"), "Nested integers must not silently lose precision in QuickJS.");
}

void check_typed_call_errors() {
    const string prefix = R"script(javascript check {"function":"x => ({ok:true})","outputs":{"ok":"boolean"},"inputs":)script";

    for (const auto* input : {
             R"({"x":{"type":"number","value":false}})",
             R"({"x":{"type":"number","value":1},"x":{"type":"number","value":2}})",
             R"({"x":{"type":"invalid","value":0}})",
             R"({"x":{"type":"number","value":{"call":"missing","output":"n"}}})"
         }) {
        require(!m1tmc::parse_experiment_script(prefix + input + "}"), "Invalid arguments must fail before invocation.");
    }

    const string call = prefix + "{}}";
    require(!m1tmc::parse_experiment_script(call + R"(
show-any boolean {"call":"check","output":"missing"})"), "Only declared outputs may be referenced.");

    for (const auto* body : {"({ok:1})", "({})", "({ok:true, extra:1})", "({ok:true, value:{bad:Infinity}})"}) {
        JavaScriptFixture fixture;
        const nlohmann::json definition{
            {"function", string("() => ") + body},
            {"inputs", nlohmann::json::object()},
            {"outputs", {{"ok", "boolean"}}}
        };

        fixture.start("javascript broken " + definition.dump() + "\nsend c2s 52 0001");
        fixture.finish();
        const auto result = fixture.runner.snapshot();

        require(
            result.phase == ExperimentPhase::Failed &&
            result.failure_source_line == 1 &&
            !result.result_values &&
            fixture.sent.empty(),
            "Invalid named results must stop before any downstream action."
        );
    }

    JavaScriptFixture fixture;
    fixture.start(R"script(javascript pending {"function":"() => new Promise(() => {})","inputs":{},"outputs":{"ok":"boolean"}}
send c2s 52 0001)script");
    fixture.context.run_for(std::chrono::seconds(7));

    const auto result = fixture.runner.snapshot();
    require(
        result.phase == ExperimentPhase::TimedOut &&
        result.failure_source_line == 1 &&
        !fixture.permission->load() &&
        fixture.sent.empty(),
        "An unresolved call must time out, revoke permission and suppress further steps: " + result.message
    );
}

void check_sequential_calls_preserve_numeric_results_and_packet_order() {
    JavaScriptFixture fixture;
    const auto second = nlohmann::json{{"function", "input => ({value: input.previous * 2})"}, {"inputs", {{"previous", "first"}}}, {"output", "value"}};
    fixture.start(javascript_command("first", "async input => ({value: input.n + 1})") + "javascript second " + second.dump() +
                  "\npacket slot c2s 52 0000\nset-value slot slotId second\nsend slot");

    fixture.finish();

    require(fixture.runner.snapshot().phase == ExperimentPhase::Completed, "Consecutive calls must resume after each one-shot JavaScript worker stops.");
    require(fixture.sent.size() == 1, "Only the final explicit Send may queue traffic after both numeric results are retained.");
    require(fixture.sent[0].identifier == 52 && fixture.sent[0].payload == std::vector{std::byte{0}, std::byte{6}}, "Real QuickJS outputs must flow through native variables and packet encoding without changing evaluation order.");
    require(fixture.runner.snapshot().queued == 1 && fixture.runner.snapshot().written == 0, "Completing the script must not turn a queued packet into a confirmed socket write.");
}

void check_invalid_results_and_rejections_suppress_later_sends() {
    const std::vector<std::pair<string, string>> cases{
        {"() => ({value: 'wrong type'})", "declared numeric output"},
        {"() => ({value: 1, extra: 2})", "declared numeric output"},
        {"async () => { throw Error('rejected fixture'); }", "rejected fixture"},
        {"() => ({value: Infinity})", "Invalid JavaScript output"}
    };

    for (const auto& [implementation, diagnostic] : cases) {
        JavaScriptFixture fixture;
        fixture.start(javascript_command("result", implementation) + "send c2s 52 0001");

        fixture.finish();

        const auto result = fixture.runner.snapshot();

        require(result.phase == ExperimentPhase::Failed, "An invalid JavaScript result must fail its originating run: " + implementation);
        require(result.message.contains(diagnostic), "The retained failure must explain the actual JavaScript boundary error: " + result.message);
        require(result.failure_source_line == 1, "JavaScript failures must retain their source node's script line.");
        require(!fixture.permission->load() && fixture.sent.empty(), "A failed JavaScript call must revoke permission before any later network action.");
    }
}

void check_cancelled_call_cannot_resume_a_replacement_execution() {
    JavaScriptFixture fixture;
    fixture.start(javascript_command("pending", "() => new Promise(() => {})") + "send c2s 52 0001");
    fixture.wait_for_pending_call();
    const auto retired_run = fixture.runner.snapshot().run_id;
    fixture.runner.stop();

    require(!fixture.permission->load(), "Stop must revoke the pending call before returning.");

    fixture.permission = std::make_shared<std::atomic<bool>>(true);
    fixture.start("send c2s 52 0002");

    fixture.finish();
    fixture.context.restart();
    fixture.context.poll();

    require(fixture.runner.snapshot().run_id != retired_run && fixture.runner.snapshot().phase == ExperimentPhase::Completed, "A cancelled call and its timer must not fail or resume a replacement execution.");
    require(fixture.sent.size() == 1 && fixture.sent[0].payload == std::vector{std::byte{0}, std::byte{2}}, "Only the explicitly submitted replacement source may send after cancellation.");
}

void check_session_replacement_invalidates_a_pending_call() {
    JavaScriptFixture fixture;
    fixture.start(javascript_command("pending", "() => new Promise(() => {})") + "send c2s 52 0001");
    fixture.wait_for_pending_call();
    fixture.binding.identity = "replacement-with-reused-number";
    ++fixture.binding.protocol_generation;

    fixture.finish();

    require(fixture.runner.snapshot().phase == ExperimentPhase::Failed && !fixture.permission->load(), "Replacing a session while JavaScript is pending must synchronously invalidate its next dispatch.");
    require(fixture.runner.snapshot().message.contains("session or protocol generation changed") && fixture.sent.empty(), "A session mismatch must take precedence over a late JavaScript result and suppress later packets.");
}

void check_await_timeout_releases_prepared_javascript() {
    JavaScriptFixture fixture;
    const auto call = javascript_command("value", "() => ({value: 1})");
    fixture.start("await c2s 52 1\n" + call + "send c2s 52 0001");
    fixture.finish();

    const auto timed_out = fixture.runner.snapshot();

    require(
        timed_out.phase == ExperimentPhase::TimedOut &&
        timed_out.failure_source_line == 1 &&
        fixture.sent.empty(),
        "Await must time out before the prepared call or any sends execute."
    );

    fixture.permission = std::make_shared<std::atomic<bool>>(true);
    bool accepted = false;
    fixture.wait_for([&] {
        if (accepted) {
            return true;
        }

        const auto result = fixture.runner.run(fixture.binding.number, *fixture.binding.protocol, call + "send c2s 52 0002", nullptr, fixture.permission);
        accepted = result.contains("started");

        require(accepted || result.contains("Previous JavaScript worker is stopping"), "A later run must either start or wait for the timed-out run's worker cleanup.");

        return accepted;
    },
        "The timed-out run must release its prepared JavaScript worker.");
    fixture.finish();

    require(
        fixture.runner.snapshot().phase == ExperimentPhase::Completed &&
        fixture.sent.size() == 1 &&
        fixture.sent.front().payload == std::vector{std::byte{0}, std::byte{2}},
        "Only the later accepted run may send after the timeout."
    );
}

}

int main() {
    try {
        check_event_calls();
        check_typed_local_calls();
        check_readable_calls();
        check_native_equivalence();
        check_typed_call_errors();
        check_sequential_calls_preserve_numeric_results_and_packet_order();
        check_invalid_results_and_rejections_suppress_later_sends();
        check_cancelled_call_cannot_resume_a_replacement_execution();
        check_session_replacement_invalidates_a_pending_call();
        check_await_timeout_releases_prepared_javascript();
        std::puts("PASS: actual QuickJS calls through execution dispatch, native packet output, cancellation and session isolation");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
