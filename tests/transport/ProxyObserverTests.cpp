// SPDX-License-Identifier: MPL-2.0

#include "ProxyStreamTests.hpp"
#include "ProxyTestSupport.hpp"

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <vector>

using m1tmc::test::require;

namespace m1tmc::test::stream {

using m1tmc::InterceptionAction;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::ProxyMode;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using std::byte;
using std::expected;
using std::make_shared;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;

void test_script_replacement_callback_binding() {
    int first_completions = 0;
    int second_completions = 0;
    vector<int> observed_calls;
    Fixture fixture;
    fixture.enter_play();

    const auto armed = fixture.server.script_replace(1, {0x34, {byte{0}, byte{6}}}, C2S, 10000, [&first_completions](expected<uint64_t, string> result) {
        require(result.has_value(), "The first replacement must complete successfully.");

        ++first_completions;
    });

    require(armed.has_value(), "The first replacement must arm.");

    fixture.server.set_packet_observer([&fixture, &observed_calls, &second_completions, calls = 0](uint64_t, const PlayPacketEvent& event) mutable {
        if (event.injected || event.delivery || event.interception || event.original.identifier != 0x34) {
            return;
        }

        observed_calls.push_back(++calls);

        if (calls != 1) {
            return;
        }

        const auto next = fixture.server.script_replace(1, {0x34, {byte{0}, byte{7}}}, C2S, 10000, [&second_completions](expected<uint64_t, string> result) {
            require(result.has_value(), "The second replacement must complete successfully.");

            ++second_completions;
        });

        require(next.has_value(), "An observer must be able to arm the next replacement after the first one is consumed.");
    });

    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));

    fixture.expect_upstream(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION));

    require(first_completions == 1 && second_completions == 0, "A replacement must complete its own callback even if an observer arms the next replacement.");

    fixture.client_packet(framed({0x34, {byte{0}, byte{4}}}, COMPRESSION));

    fixture.expect_upstream(framed({0x34, {byte{0}, byte{7}}}, COMPRESSION));

    require(
        first_completions == 1 &&
        second_completions == 1 &&
        observed_calls == vector<int>{1, 2},
        "Replacement callbacks and mutable observer state must persist independently across packets."
    );
}

void test_observer_stop_during_hold(bool stop_on_decision) {
    vector<PlayPacketEvent> events;

    Fixture fixture;
    fixture.enter_play();

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.server.set_packet_observer([&fixture, &events, stop_on_decision](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);
        const bool packet = !event.injected && !event.delivery && !event.interception && event.original.identifier == 0x34;
        const bool held = event.interception && event.interception->action == "held";

        if ((stop_on_decision && held) || (!stop_on_decision && packet)) {
            fixture.server.stop();
        }
    });
    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));
    fixture.until([&fixture] { return fixture.server.session_snapshots().empty(); });
    fixture.context.restart();
    fixture.context.run();

    size_t closures = 0;

    for (const PlayPacketEvent& event : events) {
        if (event.interception && event.interception->action == "session_closed") {
            ++closures;
        }
    }

    require(closures == 1, "Stopping from a packet or hold observer must clear the hold once and leave no live timeout callback.");
}

void test_observer_stop_during_injection() {
    vector<PlayPacketEvent> events;
    vector<PlayPacketEvent> dispatched;
    const auto dispatcher = make_shared<PlayPacketEventDispatcher>([&dispatched](const PlayPacketEvent& event) { dispatched.push_back(event); });
    uint64_t send_sequence = 0;
    Fixture fixture(ProxyMode::AgentIntercept, dispatcher);
    fixture.enter_play();

    fixture.server.set_packet_observer([&fixture, &events, &send_sequence](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);

        if (event.injected) {
            send_sequence = event.sequence;
            fixture.server.stop();
        }
    });
    const auto sent = fixture.server.script_send(1, {0x34, {byte{0}, byte{8}}}, C2S);

    require(!sent && sent.error().contains("closed"), "Stopping during injection publication must reject the send instead of reporting it queued.");

    fixture.context.restart();
    fixture.context.run();
    size_t failures = 0;

    for (const PlayPacketEvent& event : events) {
        if (event.delivery) {
            require(event.delivery->send_sequence == send_sequence && !event.delivery->written, "The rejected injection must retain its own failed receipt.");

            ++failures;
        }
    }

    require(send_sequence != 0 && failures == 1, "A rejected injection must publish exactly one failure receipt.");

    dispatcher->close();
    bool injection_recorded = false;
    bool receipt_recorded = false;

    for (const PlayPacketEvent& event : dispatched) {
        if (event.injected && event.sequence == send_sequence) {
            injection_recorded = true;
        }

        if (event.delivery && event.delivery->send_sequence == send_sequence) {
            require(injection_recorded && !receipt_recorded, "The dispatcher must record the injection before its cancellation receipt exactly once.");

            receipt_recorded = true;
        }
    }

    require(injection_recorded && receipt_recorded, "Observer-triggered closure must retain ordered injection and cancellation events.");
}

void test_observer_stop_during_release() {
    vector<PlayPacketEvent> events;

    Fixture fixture;
    fixture.enter_play();

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));
    fixture.until([&fixture] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const uint64_t held_sequence = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.set_packet_observer([&fixture, &events](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);

        if (event.interception && event.interception->action == "forward") {
            fixture.server.stop();
        }
    });
    const string result = fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held_sequence});

    require(result.contains("closed"), "Stopping during release publication must report failure instead of reporting a queued release.");

    fixture.context.restart();
    fixture.context.run();
    size_t failures = 0;

    for (const PlayPacketEvent& event : events) {
        if (event.delivery) {
            require(event.delivery->held_sequence == held_sequence && !event.delivery->written, "A rejected release must keep its held-packet identity.");

            ++failures;
        }
    }

    require(failures == 1, "A release cancelled by its observer must produce exactly one failed receipt.");
}

void test_nested_injection_order() {
    bool second_queued = false;
    Fixture fixture;
    fixture.enter_play();

    fixture.server.set_packet_observer([&fixture, &second_queued](uint64_t, const PlayPacketEvent& event) {
        if (event.injected && event.original.payload == vector<byte>{byte{0}, byte{6}}) {
            const auto next = fixture.server.script_send(1, {0x34, {byte{0}, byte{7}}}, C2S);

            require(next.has_value(), "An injection observer must be able to queue a following injection.");

            second_queued = true;
        }
    });
    const auto first = fixture.server.script_send(1, {0x34, {byte{0}, byte{6}}}, C2S);

    require(first && second_queued, "Both injections must queue before the event loop resumes.");

    const auto expected_data = joined(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION), framed({0x34, {byte{0}, byte{7}}}, COMPRESSION));

    fixture.expect_upstream(expected_data);
}

}
