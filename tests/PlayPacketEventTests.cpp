#include "events/PlayPacketEventDispatcher.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "transport/PacketWriteQueue.hpp"
#include <boost/asio/error.hpp>

#include <chrono>
#include <cstddef>
#include <future>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using m1tmc::Difficulty;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::PlayPacketEventSource;
using m1tmc::PlayPacketTransformAction;
using m1tmc::ProtocolState;
using std::byte;
using std::chrono::seconds;
using std::future_status;
using std::move;
using std::promise;
using std::runtime_error;
using std::string;
using std::vector;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

void test_interception_write_receipts() {
    PlayPacketEventSource source;
    m1tmc::PacketWriteQueue queue;
    vector<PlayPacketEvent> receipts;
    const auto enqueue = [&](std::uint64_t held_sequence) {
        const auto release = source.make_interception_event(SERVERBOUND, 52, held_sequence, "forward", 1, 2);
        auto pending = std::make_shared<m1tmc::PendingPacketWrite>();
        pending->data = {byte{0}, byte{1}};
        pending->completion = [&, sequence = release.sequence, held_sequence](const boost::system::error_code& error, std::size_t) {
            receipts.push_back(source.make_delivery_event(sequence, SERVERBOUND, 52, !error, error ? error.message() : "", held_sequence));
        };
        require(queue.push(pending), "Release must fit the write queue.");
        return release;
    };
    const auto first = enqueue(42);
    require(receipts.empty(), "Queueing a release must not claim that it was written.");
    const auto active = queue.begin_write();
    queue.complete_write();
    active->completion({}, active->data.size());
    require(receipts.size() == 1 && receipts[0].delivery->written && receipts[0].delivery->held_sequence == 42, "Successful completion must identify the held packet.");
    require(receipts[0].delivery->send_sequence == first.sequence && receipts[0].sequence > first.sequence && receipts[0].session_id == first.session_id, "Receipt must correlate with its release event using a distinct event sequence.");
    const auto second = enqueue(100);
    const auto third = enqueue(200);
    const auto cancelled_active = queue.begin_write();
    queue.cancel(boost::asio::error::operation_aborted);
    queue.cancel(boost::asio::error::operation_aborted);
    require(receipts.size() == 3, "Disconnect must fail active and pending releases once each.");
    require(!receipts[1].delivery->written && !receipts[2].delivery->written && !receipts[1].delivery->error.empty(), "Cancelled releases must report failure rather than delivery.");
    require(receipts[1].delivery->send_sequence == second.sequence && receipts[2].delivery->send_sequence == third.sequence, "Cancellation receipts must retain their own release identities.");
    require(cancelled_active->data.size() == 2 && !queue.begin_write(), "Cancellation must preserve the active buffer lifetime and empty the queue.");
}

void test_source_identity_order_and_outcomes() {
    PlayPacketEventSource source;
    PlayPacketEventSource other;
    auto first = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{1}}}, CLIENTBOUND, {Difficulty::Hard, 0}, true);
    const auto second = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{0}}}, SERVERBOUND, {Difficulty::Hard, 0}, true);
    const auto third = other.make_event(MinecraftPacket{0x7FFF, {byte{0xFF}}}, CLIENTBOUND, {}, true);
    require(first.session_id == second.session_id && first.session_id != third.session_id, "Sessions must have separate identities.");
    require(first.sequence == 1 && second.sequence == 2 && third.sequence == 1, "Sequence must increase across both directions within each session.");
    require(first.timestamp_unix_us > 0 && second.elapsed_us >= first.elapsed_us && first.elapsed_us >= 0, "Events must have wall-clock and monotonic timing.");
    require(first.original.payload == vector<byte>{byte{1}, byte{1}}, "Original bytes must survive transformation.");
    require(first.transform && first.transform->packet && first.transform->packet->payload == vector<byte>{byte{3}, byte{1}}, "Event must contain replacement bytes.");
    require(first.transform->applied_rules.size() == 1 && first.transform->applied_rules[0].rule_name == "force_difficulty", "Event must retain rule provenance.");
    require(second.transform && second.transform->action == PlayPacketTransformAction::Pass, "Matching slot zero must record Pass.");
    require(!third.original.name && !third.typed_packet && third.original.payload == vector<byte>{byte{0xFF}}, "Unknown packets must retain opaque bytes.");
    const auto disabled = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{0}}}, CLIENTBOUND, {Difficulty::Hard, 0}, false);
    require(disabled.transform && disabled.transform->action == PlayPacketTransformAction::Pass, "Observation-only modes must not enable configured transformations.");
    const auto malformed = source.make_event(MinecraftPacket{0x0A, {byte{4}}}, CLIENTBOUND, {}, true);
    require(malformed.decode_error && !malformed.transform && malformed.original.payload == vector<byte>{byte{4}}, "Decode failures must remain inspectable without claiming Pass.");
    const auto invalid_policy = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{0}}}, CLIENTBOUND, {static_cast<Difficulty>(4), 0}, true);
    require(invalid_policy.transform_error && !invalid_policy.transform, "Transform failures must produce an error event without a replacement.");
}

void test_dispatcher_order_ownership_and_drain() {
    vector<PlayPacketEvent> received;
    PlayPacketEventSource source;
    PlayPacketEventDispatcher dispatcher([&received](const PlayPacketEvent& event) { received.push_back(event); });
    auto event = source.make_event(MinecraftPacket{0x7FFF, {byte{0x42}}}, CLIENTBOUND, {}, false);
    require(dispatcher.publish(event), "Event should be accepted.");
    event.original.payload[0] = byte{0};
    for (int index = 0; index < 20; ++index) {
        require(dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, SERVERBOUND, {}, false)), "Queue should accept small events.");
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
    PlayPacketEventDispatcher dispatcher([&](const PlayPacketEvent& event) {
        if (event.sequence == 1) {
            entered.set_value();
            release_future.wait();
        }
        received.push_back(event);
        if (event.sequence == 2) {
            second_processed.set_value();
        }
    }, 1);
    const bool first = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false));
    const bool started = entered_future.wait_for(seconds(3)) == future_status::ready;
    if (!first || !started) {
        release.set_value();
        require(false, "Worker must start processing the first event.");
    }
    const bool second = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false));
    const bool third = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false));
    release.set_value();
    const bool progressed = second_future.wait_for(seconds(3)) == future_status::ready;
    const bool fourth = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false));
    dispatcher.close();
    require(second && !third && progressed && fourth, "Bounded queue must accept or reject immediately while the sink is blocked.");
    require(dispatcher.dropped_events() == 1 && received.size() == 3, "Overflow must be counted without stopping the worker.");
    require(received.back().sequence == 4 && received.back().dropped_events_before == 1, "Next accepted event must report the loss and preserve its sequence gap.");
}

void test_byte_limit_and_sink_failure_isolation() {
    PlayPacketEventSource source;
    PlayPacketEventDispatcher small([](const PlayPacketEvent&) {}, 10, 1);
    require(!small.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false)), "Byte limit must reject oversized events independently of event count.");
    small.close();
    require(small.dropped_events() == 1, "Oversized event must be counted as lost.");
    int received = 0;
    PlayPacketEventDispatcher failing([&received](const PlayPacketEvent&) {
        if (++received == 1) {
            throw runtime_error("Sink failure fixture");
        }
    });
    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false)), "First event should enqueue.");
    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND, {}, false)), "Later event should enqueue.");
    failing.close();
    require(received == 2 && failing.sink_failures() == 1, "Sink exceptions must not terminate the worker or affect packet processing.");
}

}

int main() {
    test_interception_write_receipts();
    test_source_identity_order_and_outcomes();
    test_dispatcher_order_ownership_and_drain();
    test_slow_sink_does_not_block_publication_and_reports_loss();
    test_byte_limit_and_sink_failure_isolation();
}
