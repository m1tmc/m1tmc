// SPDX-License-Identifier: MPL-2.0

#include "JavaScriptTestSupport.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "scripting/JavaScriptRuntime.hpp"

#include <atomic>
#include <iostream>
#include <limits>

namespace {

using m1tmc::JavaScriptLimits;
using m1tmc::JavaScriptRuntime;
using m1tmc::test::require;
using m1tmc::test::javascript::finish_with_deadline;
using m1tmc::test::javascript::ManualClock;
using nlohmann::json;
using std::string;
using std::chrono::milliseconds;

template <class Result>
Result finish(std::future<Result> future) {
    return finish_with_deadline(std::move(future), "Calls must always complete within a finite host deadline.");
}

void start(JavaScriptRuntime& runtime) {
    const auto result = runtime.start();

    require(result.has_value(), result ? "" : result.error());
}

void test_values_and_ownership() {
    JavaScriptRuntime stopped;

    require(!finish(stopped.invoke("input => input", 1)), "Calls cannot execute before runtime startup.");

    JavaScriptRuntime runtime;
    start(runtime);
    json input{{"a", 2}, {"b", 3}, {"nested", {true, "text", nullptr}}};
    auto future = runtime.invoke("input => ({sum: input.a + input.b, nested: input.nested})", input, "sum-node.js");
    input["a"] = 99;
    const auto result = finish(std::move(future));

    require(result && *result == json{{"sum", 5}, {"nested", {true, "text", nullptr}}}, "Typed input and output transfers must own their data and execute real JavaScript.");

    runtime.close();

    require(runtime.snapshot().stopped && !finish(runtime.invoke("() => 99", nullptr)), "A completed callable runtime must stop and never accept another invocation.");

    JavaScriptRuntime modified_globals;
    start(modified_globals);
    const auto preserved = finish(modified_globals.invoke("() => { JSON.stringify = () => 'null'; Object.prototype.toJSON = () => 99; return {value: [1, true]}; }", nullptr));

    require(preserved && *preserved == json{{"value", {1, true}}}, "User changes to JavaScript globals must not corrupt output transfer.");

    JavaScriptRuntime large_value;
    start(large_value);
    const auto large = finish(large_value.invoke("() => 'x'.repeat(8192)", nullptr));

    require(large && *large == string(8192, 'x'), "Value transfer must use its own budget and never truncate at the diagnostic message limit.");

    JavaScriptRuntime loaded;
    start(loaded);

    require(finish(loaded.load("let untouched = 1;")).has_value(), "Legacy script loading must remain available.");
    require(!finish(loaded.invoke("() => 99", nullptr)), "A call cannot replace or share the root of an already loaded automation script.");

    JavaScriptLimits limits;
    limits.queued_bytes = 1;
    JavaScriptRuntime bounded(limits);
    start(bounded);
    const auto rejected = finish(bounded.invoke("() => 99", nullptr));

    require(!rejected && rejected.error() == "JavaScript task queue is full.", "Queue rejection must resolve the caller's value future directly.");
}

void test_async_completion_and_event_api() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    start(runtime);
    auto future = runtime.invoke("async input => { await m1tmc.delay(10); return {value: input * 2}; }", 6);

    require(finish(runtime.synchronize()).has_value(), "The existing scheduler must accept callable work.");
    require(future.wait_for(milliseconds(0)) != std::future_status::ready, "An asynchronous call must not finish before its timer.");
    require(!finish(runtime.invoke("() => 999", nullptr)), "A pending callable runtime must reject another root without disturbing its request.");

    clock.elapsed = 9;
    static_cast<void>(finish(runtime.synchronize()));

    require(future.wait_for(milliseconds(0)) != std::future_status::ready, "Call timers must retain exact existing boundaries.");

    clock.elapsed = 10;
    static_cast<void>(finish(runtime.synchronize()));
    const auto result = finish(std::move(future));

    require(result && *result == json{{"value", 12}}, "Promise results must complete through the existing asynchronous scheduler.");

    JavaScriptRuntime observer({}, 7);
    start(observer);
    auto observed = observer.invoke(R"JS(async () => {
        return await new Promise(resolve => m1tmc.onPacket(packet => {
            resolve({session: packet.sessionId, generation: packet.proxyGeneration, bytes: Array.from(packet.payload)});
        }));
    })JS",
                                    nullptr);

    require(finish(observer.synchronize()).has_value(), "Callables must be able to use existing packet APIs on the same worker.");

    m1tmc::PlayPacketEventSource source;
    const auto packet = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer});
    m1tmc::PlayPacketEventDispatcher dispatcher(observer.packet_sink());

    require(dispatcher.publish(packet), "The actual Community dispatcher must reach callable subscriptions.");

    dispatcher.close();
    const auto value = finish(std::move(observed));

    require(value && *value == json{{"session", source.identity()}, {"generation", "7"}, {"bytes", {0, 5}}}, "Callable event APIs must preserve actual payload and lifecycle identity rather than synthesizing JavaScript observations.");
}

void test_invalid_inputs_outputs_and_errors() {
    const std::vector<string> implementations{
        "not a function !",
        "42",
        "() => { throw Error('intentional'); }",
        "async () => { throw Error('rejected'); }",
        "() => undefined",
        "() => NaN",
        "() => ({nested: Infinity})",
        "() => ({method() {}})",
        "() => 2n",
        "() => { const value = {}; value.self = value; return value; }",
        "() => new Date()",
        "() => new Uint8Array(3)",
        "() => new Array(3)",
        "() => { const a = new Array(1); a.extra = 1; return a; }",
        "() => ({get value() { return 1; }})",
        "() => 9007199254740992"
    };

    for (const auto& implementation : implementations) {
        JavaScriptRuntime runtime;
        start(runtime);
        const auto result = finish(runtime.invoke(implementation, nullptr, "broken-node.js"));

        require(!result && !result.error().empty(), "Invalid implementations, exceptions and lossy output values must produce explicit failures.");

        if (implementation.find("intentional") != string::npos || implementation.find("rejected") != string::npos) {
            require(result.error().find("broken-node.js") != string::npos, "Thrown and rejected exceptions must retain source context.");
        }
    }

    JavaScriptRuntime runtime;
    start(runtime);

    require(!finish(runtime.invoke("value => value", std::numeric_limits<double>::infinity())), "Nonfinite host inputs must not be silently converted to null.");
    require(!finish(runtime.invoke("value => value", std::uint64_t{9007199254740993ULL})), "Unsafe integer inputs must not silently lose precision.");
    require(!finish(runtime.invoke("value => value", json::binary({1, 2}))), "Byte values require a future explicit representation, not an accidental JSON encoding.");
    require(finish(runtime.invoke("value => value", 1)).has_value(), "Rejected host inputs must not consume the runtime's root invocation.");
}

void test_limits_cancellation_and_teardown() {
    ManualClock clock;
    JavaScriptLimits limits;
    limits.call_timeout = milliseconds(10);
    JavaScriptRuntime timeout(limits, 0, [&] { return clock.now(); });
    start(timeout);
    auto pending = timeout.invoke("() => new Promise(() => {})", nullptr);
    static_cast<void>(finish(timeout.synchronize()));
    clock.elapsed = 10;
    static_cast<void>(finish(timeout.synchronize()));
    const auto expired = finish(std::move(pending));

    require(!expired && expired.error().find("timeout") != string::npos, "A pending Promise with no timer must have a finite monotonic call deadline.");

    limits.turn_time = milliseconds(5);

    JavaScriptRuntime runaway(limits);
    start(runaway);

    require(!finish(runaway.invoke("() => { while (true) {} }", nullptr)), "Runaway functions must obey the existing execution budget.");

    limits.value_bytes = 16;

    JavaScriptRuntime output(limits);
    start(output);

    require(!finish(output.invoke("() => 'x'.repeat(100)", nullptr)), "Transferred output bytes must be bounded independently of the heap.");

    JavaScriptRuntime input(limits);
    start(input);

    require(!finish(input.invoke("value => value", string(17, 'x'))), "Transferred input bytes must be bounded before execution.");

    JavaScriptLimits active_limits;
    active_limits.turn_time = std::chrono::seconds(1);
    JavaScriptRuntime active(active_limits);
    start(active);
    auto executing = active.invoke("() => { m1tmc.log('call active'); while (true) {} }", nullptr);
    bool entered = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);

    while (!entered && std::chrono::steady_clock::now() < deadline) {
        for (const auto& message : active.take_messages()) {
            entered = entered || message.text == "call active";
        }

        std::this_thread::yield();
    }

    active.cancel();

    require(entered && !finish(std::move(executing)), "Explicit cancellation must interrupt an active callable and complete its future exactly once.");

    for (unsigned cycle = 0; cycle < 8; ++cycle) {
        std::future<JavaScriptRuntime::CallResult> future;

        {
            JavaScriptRuntime runtime;
            start(runtime);
            future = runtime.invoke("async () => { await m1tmc.delay(86400000); return 'late'; }", nullptr);
            static_cast<void>(finish(runtime.synchronize()));
            runtime.cancel();
        }

        const auto cancelled = finish(std::move(future));

        require(!cancelled, "Cancellation and runtime teardown must complete pending futures without late output.");
    }
}

void test_cancel_during_call_handoff() {
    for (unsigned cycle = 0; cycle < 500; ++cycle) {
        JavaScriptRuntime runtime;
        start(runtime);
        auto result = runtime.invoke("async () => { await m1tmc.delay(86400000); return 'late'; }", nullptr);

        if (cycle % 2) {
            std::this_thread::yield();
        }

        runtime.cancel();
        runtime.close();

        require(!finish(std::move(result)), "Cancelling queued, selected and active calls must resolve their futures explicitly rather than abandon promises.");
    }
}

}

int main() {
    try {
        test_values_and_ownership();
        test_async_completion_and_event_api();
        test_invalid_inputs_outputs_and_errors();
        test_limits_cancellation_and_teardown();
        test_cancel_during_call_handoff();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
