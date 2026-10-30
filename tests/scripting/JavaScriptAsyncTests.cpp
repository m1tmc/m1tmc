// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "scripting/JavaScriptRuntime.hpp"

#include <atomic>
#include <iostream>

namespace {

using m1tmc::JavaScriptLimits;
using m1tmc::JavaScriptRuntime;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::PlayPacketEventSource;
using m1tmc::PlayPacketSessionEvent;
using m1tmc::ProtocolState;
using m1tmc::test::require;
using std::byte;
using std::string;
using std::chrono::milliseconds;

struct ManualClock {
    std::atomic<std::int64_t> elapsed{0};

    auto now() const { return std::chrono::steady_clock::time_point(milliseconds(elapsed.load())); }
};

auto finish(std::future<JavaScriptRuntime::Result> future) {
    require(future.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "Asynchronous host barriers must have finite completion.");
    return future.get();
}

void succeeded(JavaScriptRuntime::Result result) {
    if (!result) {
        throw std::runtime_error(result.error());
    }
}

void settle(JavaScriptRuntime& runtime) {
    for (unsigned turn = 0; turn < 12; ++turn) {
        const auto result = finish(runtime.synchronize());
        if (!result) {
            for (const auto& message : runtime.take_messages()) {
                std::cerr << message.text << '\n';
            }
        }
        succeeded(result);
    }
}

void load(JavaScriptRuntime& runtime, const string& script) {
    succeeded(runtime.start());
    succeeded(finish(runtime.load(script, "async-test.js")));
}

auto packet(PlayPacketEventSource& source, unsigned slot = 5, std::uint64_t generation = 1) {
    auto result = source.make_received_event({52, {byte{0}, static_cast<byte>(slot)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    result.protocol_generation = generation;
    return result;
}

void dispatch(JavaScriptRuntime& runtime, PlayPacketEvent event) {
    PlayPacketEventDispatcher dispatcher(runtime.packet_sink(), {}, runtime.session_sink(), runtime.loss_sink());
    require(dispatcher.publish(std::move(event)), "The real Community dispatcher must accept the observation.");
    dispatcher.close();
    settle(runtime);
}

void session(JavaScriptRuntime& runtime, const PlayPacketEventSource& source, bool closed, std::uint64_t generation = 1) {
    PlayPacketEventDispatcher dispatcher(runtime.packet_sink(), {}, runtime.session_sink(), runtime.loss_sink());
    require(dispatcher.publish_session({source.identity(), {772, ProtocolState::Play, PacketDirection::ClientToServer}, generation, closed}),
        "Session lifecycle notifications must use the existing ordered dispatcher.");
    dispatcher.close();
    settle(runtime);
}

auto messages(JavaScriptRuntime& runtime) {
    std::vector<string> result;
    for (const auto& message : runtime.take_messages()) {
        require(!message.error, message.text);
        result.push_back(message.text);
    }
    return result;
}

void test_timers_and_promise_composition() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    load(runtime, R"JS(
        const cancelled = setTimeout(() => { throw Error('cleared timer ran'); }, 5);
        clearTimeout(cancelled);
        setTimeout(value => m1tmc.log(value), 10, 'first');
        Promise.all([m1tmc.delay(10), m1tmc.delay(20)]).then(() => m1tmc.log('all'));
        setTimeout(() => m1tmc.log('second'), 10);
        const delay = m1tmc.delay(500);
        delay.catch(error => m1tmc.log(error.name));
        if (!delay.cancel() || delay.cancel()) throw Error('cancel is not idempotent');
    )JS");
    settle(runtime);
    require(messages(runtime) == std::vector<string>{"AbortError"}, "Explicit cancellation must reject once without waiting for its timer.");
    clock.elapsed = 9;
    settle(runtime);
    require(messages(runtime).empty(), "Timers must not fire early.");
    clock.elapsed = 10;
    settle(runtime);
    require(messages(runtime) == std::vector<string>{"first", "second"}, "Equal timer deadlines must retain registration order and arguments.");
    clock.elapsed = 20;
    settle(runtime);
    require(messages(runtime) == std::vector<string>{"all"} && runtime.snapshot().pending_timers == 0,
        "Promise.all must compose independent delays and release all timer handles.");
}

void test_observe_extract_and_competing_waits() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 7, [&] { return clock.now(); });
    load(runtime, R"JS(
        const remove = m1tmc.onPacket(async first => {
            remove();
            const slot = first.decoded.fields.find(field => field.name === 'slotId').integer;
            m1tmc.log('observed:' + slot);
            const predicate = next => next.id === first.id && next.decoded.status === 'complete'
                && next.decoded.fields.find(field => field.name === 'slotId').integer === '6';
            const one = m1tmc.waitPacket(predicate, {session: first, timeoutMs: 100});
            const two = m1tmc.waitPacket(next => {
                const matched = predicate(next);
                next.payload[1] = 99;
                return matched;
            }, {session: first, timeoutMs: 100});
            const values = await Promise.all([one, two]);
            if (values[0].payload[1] !== 6 || values[1].payload[1] !== 6) throw Error('mutable predicate input escaped');
            m1tmc.log('matched:' + values[0].sequence + ':' + values[1].sequence);
        });
    )JS");
    PlayPacketEventSource first;
    PlayPacketEventSource other;
    dispatch(runtime, packet(first));
    require(messages(runtime) == std::vector<string>{"observed:5"},
        "An event callback must extract existing decoded fields and suspend without blocking delivery.");
    dispatch(runtime, packet(other, 6));
    auto injected = packet(first, 6);
    injected.origin = m1tmc::PlayPacketOrigin::Injected;
    injected.injected = true;
    dispatch(runtime, std::move(injected));
    auto malformed = packet(first, 6);
    malformed.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
    dispatch(runtime, std::move(malformed));
    dispatch(runtime, first.make_delivery_event(1, {772, ProtocolState::Play, PacketDirection::ClientToServer}, 52, true, ""));
    require(messages(runtime).empty(), "Wrong sessions, injected packets, malformed packets and delivery feedback must not resolve original-packet waits.");
    clock.elapsed = 99;
    const auto matching = packet(first, 6);
    const auto sequence = std::to_string(matching.sequence);
    dispatch(runtime, matching);
    require(messages(runtime) == std::vector<string>{"matched:" + sequence + ':' + sequence},
        "Competing waits must independently resolve from the same immutable original observation.");
    require(runtime.snapshot().pending_timers == 0, "Matching waits must clear their timeout timers.");
}

void test_timeout_and_predicate_errors() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    load(runtime, R"JS(
        const remove = m1tmc.onPacket(first => {
            remove();
            m1tmc.waitPacket(() => true, {session: first, timeoutMs: 10}).catch(error => m1tmc.log(error.name));
            m1tmc.waitPacket(() => { throw Error('predicate'); }, {session: first}).catch(error => m1tmc.log(error.message));
            m1tmc.waitPacket(async () => true, {session: first}).catch(error => m1tmc.log(error.name));
        });
    )JS");
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    clock.elapsed = 10;
    dispatch(runtime, packet(source));
    require(messages(runtime) == std::vector<string>{"TimeoutError", "predicate", "TypeError"},
        "A packet at the exact deadline must time out; thrown or asynchronous predicates must never count as a match.");
}

void test_subscription_order_and_removal() {
    JavaScriptRuntime runtime;
    load(runtime, R"JS(
        let removeSecond;
        let once = true;
        const removeFirst = m1tmc.onPacket(() => {
            m1tmc.log('first');
            removeSecond();
            if (once) {
                once = false;
                m1tmc.onPacket(() => m1tmc.log('new'));
            }
        });
        removeSecond = m1tmc.onPacket(() => { throw Error('removed listener ran'); });
    )JS");
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    require(messages(runtime) == std::vector<string>{"first"},
        "Removing a later listener during dispatch must take effect immediately; additions wait for another packet.");
    dispatch(runtime, packet(source));
    require(messages(runtime) == std::vector<string>{"first", "new"}, "Old unsubscribe handles must not remove replacement listeners.");
}

void test_session_and_generation_invalidation() {
    for (bool closed : {false, true}) {
        ManualClock clock;
        JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
        load(runtime, R"JS(
            const remove = m1tmc.onPacket(first => {
                remove();
                m1tmc.waitPacket(() => true, {session: first}).catch(error => m1tmc.log('wait:' + error.name));
                m1tmc.delay(50, {session: first}).catch(error => m1tmc.log('delay:' + error.name));
                m1tmc.onPacket(() => { throw Error('stale subscription ran'); }, {session: first});
                m1tmc.onPacket(() => {
                    try {
                        m1tmc.waitPacket(() => true, {session: first});
                    } catch (error) {
                        m1tmc.log('stale:' + error.name);
                    }
                });
            });
            setTimeout(() => m1tmc.log('runtime timer'), 50);
        )JS");
        PlayPacketEventSource source;
        dispatch(runtime, packet(source));
        session(runtime, source, closed, closed ? 1 : 2);
        require(messages(runtime) == std::vector<string>{"wait:SessionInvalidatedError", "delay:SessionInvalidatedError"},
            "Ordered session closure or generation changes must invalidate waits, scoped delays and subscriptions.");
        dispatch(runtime, packet(source));
        require(messages(runtime) == std::vector<string>{"stale:SessionInvalidatedError"},
            "A late old packet or retained scope must not revive an invalid session binding.");
        clock.elapsed = 50;
        settle(runtime);
        require(
            messages(runtime) == std::vector<string>{"runtime timer"}, "Unscoped timers belong to the proxy runtime, independently of individual sessions.");
    }
}

void test_loss_and_lifecycle_overflow() {
    for (bool lifecycle : {false, true}) {
        JavaScriptRuntime runtime;
        load(runtime, R"JS(
            const remove = m1tmc.onPacket(first => {
                remove();
                m1tmc.waitPacket(() => true, {session: first}).catch(error => m1tmc.log(error.name));
            });
        )JS");
        PlayPacketEventSource source;
        dispatch(runtime, packet(source));
        std::promise<void> entered;
        auto entered_future = entered.get_future();
        std::promise<void> release;
        auto released = release.get_future().share();
        bool blocked = false;
        PlayPacketEventDispatcher dispatcher(
            [&](const auto&) {
                if (!blocked) {
                    blocked = true;
                    entered.set_value();
                    released.wait();
                }
            },
            1, 1024 * 1024, {}, [](const PlayPacketSessionEvent&) { return false; }, runtime.loss_sink());
        require(dispatcher.publish(packet(source)), "The controlled output worker must accept its blocking fixture.");
        require(entered_future.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "The output worker must enter before saturation is tested.");
        require(dispatcher.publish(packet(source)), "One event must fill the controlled output queue.");
        const bool accepted = lifecycle ? dispatcher.publish_session({source.identity(), {772, ProtocolState::Play, PacketDirection::ClientToServer}, 1, true})
                                        : dispatcher.publish(packet(source));
        release.set_value();
        dispatcher.close();
        require(!accepted, "A full output queue must expose loss instead of silently accepting an observation.");
        if (lifecycle) {
            require(!finish(runtime.synchronize()), "Losing lifecycle evidence must stop the runtime before stale asynchronous work can continue.");
            runtime.close();
            const auto errors = runtime.take_messages();
            require(!errors.empty() && errors.back().error && errors.back().text.find("lifecycle observations were lost") != string::npos,
                "Lifecycle loss must produce an explicit terminal diagnostic.");
        } else {
            settle(runtime);
            require(messages(runtime) == std::vector<string>{"EventLossError"},
                "Output loss must reject a pending wait even if no later packet reaches JavaScript.");
        }
    }
}

void test_limits_failure_and_shutdown() {
    ManualClock clock;
    JavaScriptLimits limits;
    limits.timers = 2;
    JavaScriptRuntime runtime(limits, 1, [&] { return clock.now(); });
    load(runtime, R"JS(
        for (let cycle = 0; cycle < 50; ++cycle) {
            const delay = m1tmc.delay(10);
            delay.catch(() => {});
            delay.cancel();
        }
        setTimeout(() => {}, 10);
        setTimeout(() => {}, 10);
        try { setTimeout(() => {}, 10); } catch (error) { m1tmc.log(error.name); }
    )JS");
    settle(runtime);
    require(messages(runtime) == std::vector<string>{"RangeError"} && runtime.snapshot().pending_timers == 2,
        "Timer budgets must be enforced and explicit cancellation must release capacity repeatedly.");
    runtime.close();
    require(runtime.snapshot().pending_timers == 0, "Shutdown must release timer callbacks without executing cancelled continuations.");

    JavaScriptRuntime failing({}, 1, [&] { return clock.now(); });
    load(failing, "setTimeout(async () => { await m1tmc.delay(1); throw Error('async failure'); }, 0);");
    settle(failing);
    clock.elapsed = 1;
    require(!finish(failing.synchronize()), "An unhandled asynchronous callback rejection must stop the runtime.");
    failing.close();
    const auto errors = failing.take_messages();
    require(!errors.empty() && errors.back().error && errors.back().text.find("async failure") != string::npos,
        "Asynchronous errors must retain useful exception information.");
}

void test_lifecycle_bypasses_slow_output() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    load(runtime, R"JS(
        const remove = m1tmc.onPacket(first => {
            remove();
            m1tmc.delay(10, {session: first}).then(() => { throw Error('stale delay'); }, error => m1tmc.log(error.name));
        });
    )JS");
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    std::promise<void> entered;
    auto entering = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    PlayPacketEventDispatcher dispatcher(
        [&](const auto&) {
            entered.set_value();
            released.wait();
        },
        {}, runtime.session_sink(), runtime.loss_sink());
    require(dispatcher.publish(packet(source)), "The output worker must accept the controlled slow sink.");
    require(entering.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "The controlled output sink must enter.");
    const bool accepted = dispatcher.publish_session({source.identity(), {772, ProtocolState::Play, PacketDirection::ClientToServer}, 1, true});
    settle(runtime);
    const auto observed = messages(runtime);
    clock.elapsed = 10;
    settle(runtime);
    release.set_value();
    dispatcher.close();
    require(accepted && observed == std::vector<string>{"SessionInvalidatedError"} && runtime.snapshot().pending_timers == 0,
        "Session invalidation must reach the worker without waiting for blocked capture/log output, and cancel scoped deadlines.");
}

void test_wait_limits_raw_loss_and_invalid_contexts() {
    for (unsigned context = 0; context < 3; ++context) {
        JavaScriptLimits limits;
        limits.packet_waits = 1;
        JavaScriptRuntime runtime(limits, 1);
        load(runtime, R"JS(
            const remove = m1tmc.onPacket(first => {
                remove();
                m1tmc.waitPacket(() => true, {session: first}).catch(error => m1tmc.log(error.name));
                try { m1tmc.waitPacket(() => true, {session: first}); } catch (error) { m1tmc.log(error.name); }
            });
        )JS");
        PlayPacketEventSource source;
        dispatch(runtime, packet(source));
        require(messages(runtime) == std::vector<string>{"RangeError"}, "Concurrent waits must have an independent finite resource limit.");
        if (context == 0) {
            auto oversized = packet(source);
            oversized.original.payload.resize(65537);
            dispatch(runtime, std::move(oversized));
            require(messages(runtime) == std::vector<string>{"EventLossError"} && runtime.snapshot().dropped_packets == 1,
                "Runtime-side payload loss must reject existing waits without requiring another accepted observation.");
        } else {
            auto changed = packet(source);
            if (context == 1) {
                changed.original.context.protocol_version = 771;
            } else {
                changed.original.context.state = ProtocolState::Configuration;
            }
            dispatch(runtime, std::move(changed));
            require(messages(runtime) == std::vector<string>{"SessionInvalidatedError"},
                "A changed protocol or state must invalidate the bound wait rather than match it.");
        }
    }

    JavaScriptLimits limits;
    limits.sessions = 1;
    JavaScriptRuntime limited(limits);
    load(limited, "m1tmc.onPacket(() => {});");
    PlayPacketEventSource first;
    PlayPacketEventSource second;
    dispatch(limited, packet(first));
    require(limited.publish(packet(second)), "The second identity must reach the bounded identity registry.");
    require(!finish(limited.synchronize()), "Session tombstones must be bounded without unsafe identity reuse.");
    limited.close();
    const auto errors = limited.take_messages();
    require(!errors.empty() && errors.back().text.find("session identity limit") != string::npos, "Identity limits need an explicit failure diagnostic.");
}

void test_timer_budget_and_pending_teardown() {
    ManualClock clock;
    JavaScriptLimits limits;
    limits.turn_time = milliseconds(10);
    JavaScriptRuntime runaway(limits, 1, [&] { return clock.now(); });
    load(runaway, "setTimeout(() => { while (true) {} }, 1);");
    clock.elapsed = 1;
    require(!finish(runaway.synchronize()), "A runaway timer callback must obey the same interruption budget as packet callbacks.");
    runaway.close();
    require(runaway.snapshot().stopped, "Timer interruption must shut down the worker safely.");

    for (unsigned cycle = 0; cycle < 8; ++cycle) {
        JavaScriptRuntime::PacketSink old_packet;
        JavaScriptRuntime::SessionSink old_session;
        JavaScriptRuntime::LossSink old_loss;
        PlayPacketEventSource source;
        {
            JavaScriptRuntime runtime({}, cycle + 1, [&] { return clock.now(); });
            load(runtime, R"JS(
                setTimeout(() => { throw Error('late timer'); }, 86400000);
                m1tmc.onPacket(async first => {
                    await m1tmc.waitPacket(() => true, {session: first});
                    throw Error('late continuation');
                });
            )JS");
            dispatch(runtime, packet(source));
            old_packet = runtime.packet_sink();
            old_session = runtime.session_sink();
            old_loss = runtime.loss_sink();
            runtime.cancel();
            runtime.close();
            require(runtime.snapshot().stopped && runtime.snapshot().pending_timers == 0 && messages(runtime).empty(),
                "Shutdown must discard pending promises and callbacks without executing user cleanup after cancellation.");
        }
        require(!old_packet(packet(source)) && !old_session({source.identity(), {}, 1, true}),
            "Retained endpoints must not reach destroyed runtimes or later generations.");
        old_loss(true);
    }
}

void test_zero_delay_fairness() {
    ManualClock clock;
    JavaScriptRuntime runtime({}, 1, [&] { return clock.now(); });
    load(runtime, R"JS(
        let timer;
        function step() {
            timer = setTimeout(step, 0);
        }
        step();
        const remove = m1tmc.onPacket(() => {
            clearTimeout(timer);
            remove();
            m1tmc.log('packet processed');
        });
    )JS");
    PlayPacketEventSource source;
    dispatch(runtime, packet(source));
    require(messages(runtime) == std::vector<string>{"packet processed"} && runtime.snapshot().pending_timers == 0,
        "Repeated zero-delay timers must yield to packet work and permit normal listener and timer removal.");
}

void test_runtime_lifecycle_queue_overflow() {
    JavaScriptLimits limits;
    limits.queued_tasks = 1;
    limits.turn_time = milliseconds(1000);
    JavaScriptRuntime runtime(limits);
    load(runtime, "m1tmc.onPacket(() => { m1tmc.log('active'); while (true) {} });");
    PlayPacketEventSource source;
    require(runtime.publish(packet(source)), "The controlled callback must start before filling its runtime queue.");
    bool active = false;
    const auto deadline = std::chrono::steady_clock::now() + milliseconds(500);
    while (!active && std::chrono::steady_clock::now() < deadline) {
        for (const auto& message : runtime.take_messages()) {
            active = active || message.text == "active";
        }
        std::this_thread::yield();
    }
    require(active, "The worker must enter JavaScript before lifecycle backpressure is tested.");
    auto barrier = runtime.synchronize();
    require(!runtime.session_sink()({source.identity(), {772, ProtocolState::Play, PacketDirection::ClientToServer}, 1, true}),
        "A full runtime queue must explicitly reject a lifecycle notification.");
    require(!finish(std::move(barrier)), "Lost lifecycle evidence must interrupt active JavaScript and cancel queued control work.");
    runtime.close();
    const auto errors = runtime.take_messages();
    require(!errors.empty() && errors.back().error && errors.back().text.find("lifecycle observations were lost") != string::npos,
        "Lifecycle overflow must retain its real failure reason when it interrupts an executing callback.");
}

void run(const char* name, void (*test)()) {
    std::cout << "RUN: " << name << std::endl;
    test();
}

}

int main() {
    run("test_timers_and_promise_composition", test_timers_and_promise_composition);
    run("test_observe_extract_and_competing_waits", test_observe_extract_and_competing_waits);
    run("test_timeout_and_predicate_errors", test_timeout_and_predicate_errors);
    run("test_subscription_order_and_removal", test_subscription_order_and_removal);
    run("test_session_and_generation_invalidation", test_session_and_generation_invalidation);
    run("test_loss_and_lifecycle_overflow", test_loss_and_lifecycle_overflow);
    run("test_limits_failure_and_shutdown", test_limits_failure_and_shutdown);
    run("test_lifecycle_bypasses_slow_output", test_lifecycle_bypasses_slow_output);
    run("test_wait_limits_raw_loss_and_invalid_contexts", test_wait_limits_raw_loss_and_invalid_contexts);
    run("test_timer_budget_and_pending_teardown", test_timer_budget_and_pending_teardown);
    run("test_zero_delay_fairness", test_zero_delay_fairness);
    run("test_runtime_lifecycle_queue_overflow", test_runtime_lifecycle_queue_overflow);
    std::cout << "PASS: asynchronous JavaScript scheduling, waits, identity, loss and lifecycle\n";
}
