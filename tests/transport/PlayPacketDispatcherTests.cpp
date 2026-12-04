// SPDX-License-Identifier: MPL-2.0

#include "PlayPacketEventTests.hpp"
#include "TestSupport.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using m1tmc::test::require;

namespace m1tmc::test::events {

using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using std::atomic;
using std::byte;
using std::future_status;
using std::map;
using std::promise;
using std::runtime_error;
using std::string;
using std::thread;
using std::vector;
using std::chrono::seconds;

void test_dispatcher_order_ownership_and_drain() {
    vector<PlayPacketEvent> received;
    PlayPacketEventSource source;
    PlayPacketEventDispatcher dispatcher([&received](const PlayPacketEvent& event) { received.push_back(event); });
    auto event = source.make_event(MinecraftPacket{0x7FFF, {byte{0x42}}}, CLIENTBOUND);

    require(dispatcher.publish(event), "Event should be accepted.");

    event.original.payload[0] = byte{0};

    for (int index = 0; index < 20; ++index) {
        require(dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, SERVERBOUND)), "Queue should accept small events.");
    }

    dispatcher.close();
    dispatcher.close();

    require(received.size() == 21 && received.front().original.payload == vector<byte>{byte{0x42}}, "Close must drain accepted events with owned payloads.");

    for (unsigned int index = 0; index < received.size(); ++index) {
        require(received[index].sequence == index + 1, "Dispatcher must preserve submission order.");
    }

    require(!dispatcher.publish(event), "Closed dispatcher must reject new events.");
}

void test_slow_sink_does_not_block_publication_and_reports_loss() {
    vector<PlayPacketEvent> received;
    promise<void> entered;
    promise<void> release;
    promise<void> second_processed;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future();
    auto second_future = second_processed.get_future();
    PlayPacketEventSource source;
    PlayPacketEventDispatcher dispatcher(
        [&](const PlayPacketEvent& event) {
            if (event.sequence == 1) {
                entered.set_value();
                release_future.wait();
            }

            received.push_back(event);

            if (event.sequence == 2) {
                second_processed.set_value();
            }
        },
        1);
    const bool first = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    const bool started = entered_future.wait_for(seconds(3)) == future_status::ready;

    if (!first || !started) {
        release.set_value();

        require(false, "Worker must start processing the first event.");
    }

    const bool second = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    const bool third = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    release.set_value();
    const bool progressed = second_future.wait_for(seconds(3)) == future_status::ready;
    const bool fourth = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));

    dispatcher.close();

    require(
        second &&
        !third &&
        progressed &&
        fourth,
        "Bounded queue must accept or reject immediately while the sink is blocked."
    );
    require(dispatcher.dropped_events() == 1 && received.size() == 3, "Overflow must be counted without stopping the worker.");
    require(received.back().sequence == 4 && received.back().dropped_events_before == 1, "Next accepted event must report the loss and preserve its sequence gap.");
}

void test_chunk_backlog_and_polling() {
    promise<void> entered;
    promise<void> release;
    auto ready = entered.get_future();
    auto resume = release.get_future();
    std::size_t received = 0;
    PlayPacketEventDispatcher dispatcher(
        [&](const PlayPacketEvent& event) {
            if (event.sequence == 1) {
                entered.set_value();
                resume.wait();
            }

            ++received;
        },
        1);
    PlayPacketEvent chunk;
    chunk.sequence = 1;
    chunk.original.context = CLIENTBOUND;
    chunk.original.name = "map_chunk";
    const bool first = dispatcher.publish(chunk);
    const bool started = ready.wait_for(seconds(3)) == future_status::ready;

    if (!first || !started) {
        release.set_value();

        require(false, "Chunk observation must enter its background decoder.");
    }

    chunk.sequence = 2;
    const bool second = dispatcher.publish(chunk);
    chunk.sequence = 3;
    const bool overflow = dispatcher.publish(chunk);
    const auto pending = dispatcher.pending_chunks();
    release.set_value();
    dispatcher.close();

    require(
        second &&
        !overflow &&
        pending == 2 &&
        dispatcher.pending_chunks() == 0 &&
        received == 2,
        "Decode diagnostics must count in-flight and queued chunks, exclude rejected input, and drain to zero."
    );

    promise<void> polled;
    auto completed = polled.get_future();
    atomic<bool> reported{false};
    PlayPacketEventDispatcher polling(
        [](const PlayPacketEvent&) {},
        [&](std::size_t pending) {
            require(pending == 0, "Idle polling must report its actual decode backlog.");

            if (!reported.exchange(true)) {
                polled.set_value();
            }
        },
        {}, {}, std::chrono::milliseconds{16});

    require(completed.wait_for(seconds(3)) == future_status::ready, "Configured background polling must progress without packet traffic.");

    polling.close();
}

void test_byte_limit_and_sink_failure_isolation() {
    PlayPacketEventSource source;
    PlayPacketEventDispatcher limited_dispatcher([](const PlayPacketEvent&) {}, 10, 1);

    require(!limited_dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "Byte limit must reject oversized events independently of event count.");

    limited_dispatcher.close();

    require(limited_dispatcher.dropped_events() == 1, "Oversized event must be counted as lost.");

    int received = 0;
    int losses = 0;
    PlayPacketEventDispatcher failing(
        [&received](const PlayPacketEvent&) {
            if (++received == 1) {
                throw runtime_error("Sink failure fixture");
            }
        },
        PlayPacketEventDispatcher::OutputPoll{}, {}, [&](bool) { ++losses; });

    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "First event should enqueue.");
    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "Later event should enqueue.");

    failing.close();

    const auto progress = failing.progress();

    require(
        progress.accepted == 2 &&
        progress.completed == 2 &&
        progress.queued_events == 0 &&
        progress.queued_bytes == 0,
        "Progress must account for failed work and subsequent successful work without retaining queued data."
    );
    require(losses == 1, "Failed observations must invalidate potentially incomplete evidence without terminating later work.");
    require(received == 2 && failing.sink_failures() == 1, "Sink exceptions must not terminate the worker or affect packet processing.");
}

void test_concurrent_publishers_and_close() {
    constexpr unsigned PRODUCER_COUNT = 4;
    constexpr unsigned EVENTS_PER_PRODUCER = 50;
    vector<PlayPacketEvent> received;
    atomic<bool> accepted{true};
    PlayPacketEventDispatcher dispatcher([&](const PlayPacketEvent& event) { received.push_back(event); });
    vector<thread> producers;

    for (unsigned producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&, producer] {
            PlayPacketEventSource source;

            for (unsigned sequence = 0; sequence < EVENTS_PER_PRODUCER; ++sequence) {
                if (!dispatcher.publish(source.make_event({0x7fff, {static_cast<byte>(producer)}}, CLIENTBOUND))) {
                    accepted.store(false);
                }
            }
        });
    }

    for (auto& producer : producers) {
        producer.join();
    }

    thread first_close([&] { dispatcher.close(); });
    thread second_close([&] { dispatcher.close(); });
    first_close.join();
    second_close.join();

    require(
        accepted.load() &&
        received.size() == PRODUCER_COUNT * EVENTS_PER_PRODUCER &&
        dispatcher.dropped_events() == 0,
        "Concurrent publication and repeated close must drain every accepted event exactly once."
    );

    map<string, std::uint64_t> sequences;
    map<string, byte> markers;

    for (const auto& event : received) {
        require(event.sequence == sequences[event.session_id] + 1, "Interleaved publishers must preserve increasing sequences within each capture session.");

        sequences[event.session_id] = event.sequence;

        if (!markers.contains(event.session_id)) {
            markers[event.session_id] = event.original.payload.front();
        }

        require(markers[event.session_id] == event.original.payload.front(), "Event payloads must remain owned by their originating capture session.");
    }

    require(sequences.size() == PRODUCER_COUNT, "Concurrent event sources must create distinct capture identities.");

    for (const auto& [identity, sequence] : sequences) {
        require(sequence == EVENTS_PER_PRODUCER, "Every capture session must retain all of its own submitted events.");
    }
}

}
