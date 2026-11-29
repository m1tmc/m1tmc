// SPDX-License-Identifier: MPL-2.0

#include "JavaScriptTestSupport.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "scripting/JavaScriptRuntime.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using m1tmc::JavaScriptLimits;
using m1tmc::JavaScriptRuntime;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using m1tmc::test::require;
using m1tmc::test::javascript::finish_with_deadline;
using m1tmc::test::javascript::succeeded;
using std::byte;
using std::string;

JavaScriptRuntime::Result finish(std::future<JavaScriptRuntime::Result> future) {
    return finish_with_deadline(std::move(future), "JavaScript work must finish within a finite host deadline.");
}

PlayPacketEvent packet(PlayPacketEventSource& source) {
    return source.make_event({52, {byte{0}, byte{5}}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
}

void test_language_and_real_event_dispatch() {
    JavaScriptRuntime runtime;
    PlayPacketEventSource source;

    require(!runtime.publish(packet(source)), "Events must not execute before explicit startup and script loading.");

    succeeded(runtime.start());

    require(!runtime.start(), "Startup must be explicit and single-use.");

    succeeded(finish(runtime.load(R"JS(
        function check(value, message) { if (!value) throw new Error(message); }
        const counter = (() => { let value = 0; return () => ++value; })();
        const retained = [];
        m1tmc.onPacket(packet => {
            check(packet.id === 52 && packet.name === 'held_item_slot', 'packet identity');
            check(packet.protocolVersion === 772 && packet.state === 'play' && packet.direction === 'c2s', 'context');
            check(packet.origin === 'synthetic' && !packet.injected && packet.sessionId.length > 0, 'provenance');
            check(packet.payload instanceof Uint8Array && packet.payload.join(',') === '0,5', 'payload');
            check(packet.decodeError === null && packet.delivery === null && packet.interception === null, 'optional metadata');
            if (retained.length) check(retained[0].payload[1] === 5, 'retained bytes');
            retained.push(packet);
            m1tmc.log(JSON.stringify({count: counter(), bytes: Array.from(packet.payload)}));
            Promise.resolve().then(() => m1tmc.log('microtask'));
        });
        m1tmc.onPacket(packet => { packet.payload[1] = 99; packet.name = 'local edit'; });
        m1tmc.onPacket(packet => check(packet.payload[1] === 5 && packet.name === 'held_item_slot', 'callback isolation'));
        check(typeof process === 'undefined' && typeof require === 'undefined' && typeof os === 'undefined', 'no external runtime or OS modules');
    )JS",
                                  "packet-demo.js")));

    require(!finish(runtime.load("m1tmc.log('replacement')")), "Replacing a loaded runtime must require an explicit new instance.");

    const auto sink = runtime.packet_sink();
    m1tmc::PlayPacketEventDispatcher dispatcher(
        [sink](const auto& event) { require(sink(event), "The existing dispatcher must enqueue a real C++ packet event."); });

    require(dispatcher.publish(packet(source)) && dispatcher.publish(packet(source)), "Synthetic Community events must enter the existing dispatcher.");

    dispatcher.close();

    require(dispatcher.sink_failures() == 0, "Dispatching packet events must not fail.");

    succeeded(finish(runtime.synchronize()));
    const auto messages = runtime.take_messages();

    require(
        messages.size() == 4 &&
        !messages[0].error &&
        messages[0].text == "{\"count\":1,\"bytes\":[0,5]}" &&
        messages[2].text == "{\"count\":2,\"bytes\":[0,5]}" &&
        messages[3].text == "microtask",
        "Functions, closures, objects, arrays, typed bytes and microtasks must produce observable results."
    );
    require(runtime.snapshot().processed_packets == 2, "Successful event turns must be counted honestly.");

    runtime.close();

    require(runtime.snapshot().stopped && !sink(packet(source)), "Closing must join the worker and reject further events.");

    std::cout << "JavaScript packet demo: " << messages[0].text << '\n';
}

void test_borrowed_name_and_payload_lifetime() {
    JavaScriptRuntime runtime;
    succeeded(runtime.start());
    succeeded(finish(runtime.load(R"JS(
        let retained;
        m1tmc.onPacket(packet => {
            if (!retained) retained = packet;
            else {
                if (retained.name !== 'temporary' || retained.payload[1] !== 5 || retained.sequence !== '18446744073709551615')
                    throw new Error('borrowed metadata or payload');
                m1tmc.log('retained');
            }
        });
    )JS")));
    PlayPacketEventSource source;
    {
        auto event = packet(source);
        string name = "temporary";
        event.original.name = name;
        event.sequence = std::numeric_limits<std::uint64_t>::max();

        require(runtime.publish(event), "The runtime must copy an event before returning.");

        event.original.payload.assign(100, byte{0xff});
        name.assign(100, 'x');
    }

    require(runtime.publish(packet(source)), "A later event must permit inspection of retained JavaScript data.");

    succeeded(finish(runtime.synchronize()));
    const auto messages = runtime.take_messages();

    require(messages.size() == 1 && messages.front().text == "retained", "Retained data must outlive C++ buffers and temporary string_views, without uint64 precision loss.");
}

void test_event_provenance() {
    JavaScriptRuntime runtime;
    succeeded(runtime.start());
    succeeded(finish(runtime.load(R"JS(
        m1tmc.onPacket(packet => {
            if (packet.delivery) {
                if (packet.payload.length || packet.delivery.sendSequence !== '9' || packet.delivery.written || packet.delivery.error !== 'write failed')
                    throw new Error('delivery provenance');
                m1tmc.log('delivery');
            } else if (packet.interception) {
                if (packet.interception.heldSequence !== '11' || packet.interception.action !== 'forward') throw new Error('interception provenance');
                m1tmc.log('interception');
            } else if (packet.decodeError) {
                if (packet.decodeError !== 'invalid_packet_data') throw new Error('decode error');
                m1tmc.log('malformed');
            } else {
                if (packet.injected !== (packet.origin === 'injected')) throw new Error('injection provenance');
                m1tmc.log(packet.origin);
            }
        });
    )JS")));
    PlayPacketEventSource source;
    const m1tmc::PacketContext context{772, ProtocolState::Play, PacketDirection::ClientToServer};

    require(runtime.publish(source.make_received_event({52, {byte{0}, byte{5}}}, context)), "Received provenance must enter the runtime unchanged.");
    require(runtime.publish(source.make_injected_event({52, {byte{0}, byte{5}}}, context)), "Injected provenance must remain explicit.");
    require(runtime.publish(source.make_delivery_event(9, context, 52, false, "write failed")), "Write feedback must remain distinct from an original packet.");
    require(runtime.publish(source.make_interception_event(context, 52, 11, "forward", 1, 2)), "Interception feedback must retain its decision identity.");
    require(runtime.publish(source.make_received_event({52, {}}, context)), "Malformed packets must retain their existing validation error.");

    succeeded(finish(runtime.synchronize()));
    const auto messages = runtime.take_messages();

    require(
        messages.size() == 5 &&
        messages[0].text == "received" &&
        messages[1].text == "injected" &&
        messages[2].text == "delivery" &&
        messages[3].text == "interception" &&
        messages[4].text == "malformed",
        "JavaScript must distinguish all existing event provenance without changing it."
    );
}

void test_exceptions_and_promises() {
    const std::array failing_sources{
        string("function ("),
        string("throw new Error('load failure')"),
        string("throw null"),
        string("Promise.reject(new Error('unhandled'))")
    };

    for (const auto& source : failing_sources) {
        JavaScriptRuntime runtime;
        succeeded(runtime.start());
        const auto result = finish(runtime.load(source, "failure.js"));

        require(!result && !runtime.take_messages().empty(), "Syntax errors, thrown values and unhandled rejections must reach the host.");
        require(!runtime.snapshot().accepting_events, "Failed script loading must not leave partially registered callbacks active.");
    }

    JavaScriptRuntime runtime;
    succeeded(runtime.start());
    succeeded(finish(runtime.load("Promise.reject(new Error('handled')).catch(() => m1tmc.log('caught')); m1tmc.onPacket(() => { throw new Error('callback failure'); });", "callback.js")));
    PlayPacketEventSource source;

    require(runtime.publish(packet(source)), "Callback failure must be exercised using an actual Community event.");
    require(!finish(runtime.synchronize()), "A failed callback must stop queued work instead of crashing the host.");

    runtime.close();
    const auto messages = runtime.take_messages();

    require(
        messages.size() == 2 &&
        messages[0].text == "caught" &&
        messages[1].error &&
        messages[1].text.contains("callback failure") &&
        messages[1].text.contains("callback.js"),
        "Error messages must include available JavaScript stack and filename information."
    );
}

void test_handled_rejections_release_only_their_own_reasons() {
    JavaScriptRuntime runtime;
    succeeded(runtime.start());
    succeeded(finish(runtime.load(R"JS(
        const reasons = [];
        const rejected = [];
        for (let index = 0; index < 32; ++index) {
            const reason = {index, payload: new Uint8Array(1024)};
            reasons.push(reason);
            rejected.push(Promise.reject(reason));
        }
        const pending = [];
        for (let index = rejected.length - 1; index >= 0; --index) {
            const reason = reasons[index];
            pending.push(rejected[index].catch(error => {
                if (error !== reason || error.index !== index || error.payload.length !== 1024) {
                    throw new Error('rejection ownership');
                }
            }));
        }
        Promise.all(pending).then(() => m1tmc.log('all handled'));
        m1tmc.onPacket(() => Promise.reject(new Error('retained unhandled reason')));
    )JS",
                                  "rejection-ownership.js")));
    const auto handled = runtime.take_messages();

    require(
        handled.size() == 1 &&
        handled.front().text == "all handled" &&
        !handled.front().error,
        "Handling many distinct promises must retain each exact reason and remove only its own rejection record."
    );

    PlayPacketEventSource source;

    require(runtime.publish(packet(source)), "An unhandled rejection must be produced by the actual packet callback path.");
    require(!finish(runtime.synchronize()), "A later unhandled rejection must stop the runtime even after earlier reasons were released.");

    runtime.close();
    const auto failures = runtime.take_messages();

    require(failures.size() == 1 && failures.front().error, "Shutdown must retain the single unhandled-rejection diagnostic.");
    require(failures.front().text.contains("retained unhandled reason") && failures.front().text.contains("rejection-ownership.js"), "The retained rejection reason must remain valid until host formatting and runtime teardown finish.");
    require(runtime.snapshot().stopped, "Rejection teardown must finish on the owning runtime worker.");
}

void test_rejection_overflow_shuts_down_safely() {
    JavaScriptLimits limits;
    limits.jobs_per_turn = 4;
    JavaScriptRuntime runtime(limits);
    succeeded(runtime.start());
    const auto result = finish(runtime.load("for (let index = 0; index < 5; ++index) Promise.reject(new Error('bounded reason ' + index));"));

    require(!result, "Retained unhandled rejections must obey the existing per-turn resource bound.");
    require(result.error() == "JavaScript rejection limit exceeded.", "Rejection overflow must report its own bounded-resource failure.");

    runtime.close();

    require(runtime.snapshot().stopped, "Overflow must release retained promises and reasons before freeing the QuickJS context.");
    require(!runtime.snapshot().accepting_events, "Overflow must leave no partially active callback runtime.");
}

void test_scheduler_clock_failures_stop_the_runtime_without_crossing_native_callbacks() {
    for (unsigned failure_read = 1; failure_read <= 12; ++failure_read) {
        std::atomic<unsigned> clock_reads{0};

        std::atomic<unsigned> failures{0};
        JavaScriptRuntime runtime({}, 7, [&] {
            if (++clock_reads == failure_read) {
                ++failures;
                throw std::runtime_error("scheduler fixture failure");
            }

            return std::chrono::steady_clock::time_point{};
        });
        succeeded(runtime.start());
        succeeded(finish(runtime.load(R"JS(
            const remove = m1tmc.onPacket(first => {
                remove();
                m1tmc.waitPacket(() => false, {session: first, timeoutMs: 60000}).catch(() => {});
            });
        )JS")));
        PlayPacketEventSource source;
        bool rejected_work = false;

        for (unsigned event = 0; event < 32 && !rejected_work; ++event) {
            auto observed = source.make_received_event({52, {byte{0}, byte{5}}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
            observed.protocol_generation = 1;
            const bool accepted = runtime.publish(observed);
            const auto result = finish(runtime.synchronize());
            rejected_work = !accepted || !result;
        }

        runtime.close();
        const auto scenario = "Scheduler failure at read " + std::to_string(failure_read) + ": ";

        require(failures == 1, scenario + "The packet-wait path must reach the injected clock failure.");
        require(rejected_work, scenario + "A scheduler failure must reject pending work rather than leaving an active packet wait.");
        require(runtime.snapshot().stopped && !runtime.snapshot().accepting_events, scenario + "Scheduler failures in host code and native bindings must permit safe worker shutdown.");

        const auto messages = runtime.take_messages();

        require(std::any_of(messages.begin(), messages.end(), [](const auto& message) { return message.error; }),
                scenario + "The host must retain an explicit failure diagnostic.");
    }
}

void test_execution_budgets() {
    const std::array runaway_scripts{
        string("while (true) {}"),
        string("function recurse() { recurse(); } recurse();"),
        string("const allocation = new ArrayBuffer(64 * 1024 * 1024);"),
        string("Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0);"),
        string("function again() { Promise.resolve().then(again); } again();")
    };

    for (const auto& script : runaway_scripts) {
        JavaScriptLimits limits;
        limits.memory_bytes = 8 * 1024 * 1024;
        limits.turn_time = std::chrono::milliseconds(20);
        limits.jobs_per_turn = 32;
        JavaScriptRuntime runtime(limits);
        succeeded(runtime.start());

        require(!finish(runtime.load(script)), "Runaway loops, recursion, allocations, blocking waits and infinite jobs must fail within configured budgets.");

        runtime.close();

        require(runtime.snapshot().stopped, "Budget failure must permit clean shutdown.");
    }

    JavaScriptLimits tiny;
    tiny.memory_bytes = 1;
    JavaScriptRuntime failed(tiny);

    require(!failed.start(), "Initialization must report an insufficient memory budget.");

    JavaScriptLimits constrained;
    constrained.memory_bytes = 1024 * 1024;
    JavaScriptRuntime delivery(constrained);
    succeeded(delivery.start());
    succeeded(finish(delivery.load("m1tmc.onPacket(() => {}); const buffers = []; try { while (true) buffers.push(new ArrayBuffer(8192)); } catch {} buffers.pop();")));
    PlayPacketEventSource source;
    auto oversized = source.make_event({0x7fff, std::vector<byte>(65536)}, {772, ProtocolState::Play, PacketDirection::ClientToServer});

    require(delivery.publish(oversized), "Host event transfer must be distinct from a JavaScript allocation failure.");
    require(!finish(delivery.synchronize()), "A typed payload allocation failure must be reported without storing exception values in JavaScript objects.");

    delivery.close();
}

void test_queue_and_cancellation() {
    JavaScriptLimits limits;
    limits.turn_time = std::chrono::seconds(1);
    limits.queued_tasks = 2;
    JavaScriptRuntime runtime(limits);
    succeeded(runtime.start());
    succeeded(finish(runtime.load("m1tmc.onPacket(p => { if (p.sequence === '1') { m1tmc.log('active'); while (true) {} } m1tmc.log('queued callback'); });")));
    PlayPacketEventSource source;

    require(runtime.publish(packet(source)), "The runaway callback must be queued off the producer thread.");

    bool active = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);

    while (!active && std::chrono::steady_clock::now() < deadline) {
        for (const auto& message : runtime.take_messages()) {
            active = active || message.text == "active";
        }

        std::this_thread::yield();
    }

    require(active, "The worker must enter JavaScript before producer responsiveness and cancellation are tested.");
    require(runtime.publish(packet(source)), "Enqueuing must remain possible while JavaScript is running.");

    auto barrier = runtime.synchronize();
    const auto rejected = finish(runtime.synchronize());

    require(!rejected && rejected.error() == "JavaScript task queue is full.", "A rejected barrier must complete with the queue diagnostic.");

    std::promise<bool> accepted;
    auto delivered = accepted.get_future();
    m1tmc::PlayPacketEventDispatcher dispatcher([&](const auto& event) { accepted.set_value(runtime.packet_sink()(event)); });

    require(dispatcher.publish(packet(source)), "Output dispatch must remain responsive while the script queue is full.");

    dispatcher.close();

    require(!delivered.get(), "A full script queue must reject dispatcher events without an unbounded backlog.");

    runtime.cancel();
    const auto cancelled = finish(std::move(barrier));

    require(!cancelled && cancelled.error() == "JavaScript runtime stopped before this task executed.", "Cancellation must resolve an accepted barrier with the shutdown diagnostic.");

    runtime.close();

    require(runtime.snapshot().stopped && runtime.snapshot().dropped_packets >= 2, "Cancellation must interrupt active JavaScript and discard queued events.");

    for (const auto& message : runtime.take_messages()) {
        require(message.text != "queued callback", "Queued callbacks must never run after cancellation.");
    }
}

void test_input_output_limits_and_teardown() {
    JavaScriptLimits limits;
    limits.source_bytes = 64;
    limits.packet_bytes = 1;
    limits.messages = 3;
    limits.message_bytes = 8;
    JavaScriptRuntime runtime(limits);
    succeeded(runtime.start());

    require(!finish(runtime.load(string(65, ' '))), "Source input limits must be checked before execution.");

    succeeded(finish(runtime.load("for (let i = 0; i < 10; ++i) m1tmc.log('0123456789');")));
    const auto messages = runtime.take_messages();

    require(
        messages.size() == 3 &&
        messages.front().text.size() == 8 &&
        runtime.snapshot().dropped_messages == 7,
        "Log output must have finite message count and byte limits."
    );

    PlayPacketEventSource source;

    require(!runtime.publish(packet(source)), "Oversized payloads must not enter the JavaScript queue.");

    JavaScriptLimits queue_limits;
    queue_limits.queued_bytes = 8192;
    JavaScriptRuntime bounded(queue_limits);
    succeeded(bounded.start());
    succeeded(finish(bounded.load("m1tmc.onPacket(() => {});")));
    const auto large = source.make_event({0x7fff, std::vector<byte>(8192)}, {772, ProtocolState::Play, PacketDirection::ClientToServer});

    require(!bounded.publish(large) && bounded.publish(packet(source)), "The queue byte limit must include event overhead and preserve room for valid smaller events.");

    succeeded(finish(bounded.synchronize()));

    require(bounded.snapshot().processed_packets == 1 && bounded.snapshot().dropped_packets == 1, "Byte overflow must be observable without corrupting later event delivery.");

    JavaScriptLimits callback_limit;
    callback_limit.callbacks = 1;
    JavaScriptRuntime callbacks(callback_limit);
    succeeded(callbacks.start());

    require(!finish(callbacks.load("m1tmc.onPacket(() => {}); m1tmc.onPacket(() => {});")), "Callback registration must be bounded.");

    for (unsigned cycle = 0; cycle < 8; ++cycle) {
        JavaScriptRuntime::PacketSink late;
        {
            JavaScriptRuntime owner;
            succeeded(owner.start());
            succeeded(finish(owner.load("m1tmc.onPacket(() => { while (true) {} });")));
            late = owner.packet_sink();

            require(late(packet(source)), "Each fresh runtime must accept its own packet callbacks.");
        }

        require(!late(packet(source)), "Retained subscriptions must safely reject after runtime destruction.");
    }
}

}

int main() {
    try {
        test_language_and_real_event_dispatch();
        test_borrowed_name_and_payload_lifetime();
        test_event_provenance();
        test_exceptions_and_promises();
        test_handled_rejections_release_only_their_own_reasons();
        test_rejection_overflow_shuts_down_safely();
        test_scheduler_clock_failures_stop_the_runtime_without_crossing_native_callbacks();
        test_execution_budgets();
        test_queue_and_cancellation();
        test_input_output_limits_and_teardown();
        std::cout << "PASS: embedded JavaScript, event snapshots, errors, budgets, cancellation and teardown\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';

        return 1;
    }
}
