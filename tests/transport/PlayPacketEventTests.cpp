// SPDX-License-Identifier: MPL-2.0

#include "PlayPacketEventTests.hpp"
#include "TestSupport.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "transport/PacketWriteQueue.hpp"

#include <boost/asio/error.hpp>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using m1tmc::test::require;

namespace m1tmc::test::events {

using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using std::byte;
using std::string;
using std::vector;

void test_explicit_packet_provenance() {
    PlayPacketEventSource source;
    const MinecraftPacket packet{52, {byte{0}, byte{1}}};
    const auto received = source.make_received_event(packet, SERVERBOUND);
    const auto injected = source.make_injected_event(packet, SERVERBOUND);
    const auto synthetic = source.make_event(packet, SERVERBOUND);
    const auto delivery = source.make_delivery_event(injected.sequence, SERVERBOUND, 52, true, {});
    const auto interception = source.make_interception_event(SERVERBOUND, 52, received.sequence, "held", 1, 2);
    const auto malformed = source.make_received_event({52, {}}, SERVERBOUND);

    require(
        received.origin == m1tmc::PlayPacketOrigin::Received &&
        !received.injected &&
        !received.decode_error,
        "Received provenance must be explicitly assigned at the live packet boundary after validation."
    );
    require(received.session_id == source.identity() && received.original.payload == packet.payload, "Session snapshots and observations must share the same immutable event identity and original bytes.");
    require(injected.origin == m1tmc::PlayPacketOrigin::Injected && injected.injected, "The injection factory must assign both origin and the existing injection flag.");

    for (const auto* event : {&synthetic, &delivery, &interception}) {
        require(event->origin == m1tmc::PlayPacketOrigin::Synthetic, "Secondary and synthetic events must never inherit received provenance.");
    }

    require(malformed.origin == m1tmc::PlayPacketOrigin::Received && malformed.decode_error, "Received origin must preserve validation failures so automation can reject them.");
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

    require(
        receipts.size() == 1 &&
        receipts[0].delivery->written &&
        receipts[0].delivery->held_sequence == 42,
        "Successful completion must identify the held packet."
    );
    require(
        receipts[0].delivery->send_sequence == first.sequence &&
        receipts[0].sequence > first.sequence &&
        receipts[0].session_id == first.session_id,
        "Receipt must correlate with its release event using a distinct event sequence."
    );

    const auto second = enqueue(100);
    const auto third = enqueue(200);
    const auto cancelled_active = queue.begin_write();

    queue.cancel(boost::asio::error::operation_aborted);
    queue.cancel(boost::asio::error::operation_aborted);

    require(receipts.size() == 3, "Disconnect must fail active and pending releases once each.");
    require(
        !receipts[1].delivery->written &&
        !receipts[2].delivery->written &&
        !receipts[1].delivery->error.empty(),
        "Cancelled releases must report failure rather than delivery."
    );
    require(receipts[1].delivery->send_sequence == second.sequence && receipts[2].delivery->send_sequence == third.sequence, "Cancellation receipts must retain their own release identities.");
    require(cancelled_active->data.size() == 2 && !queue.begin_write(), "Cancellation must preserve the active buffer lifetime and empty the queue.");
}

void test_write_queue_resource_limits() {
    m1tmc::PacketWriteQueue queue;

    for (std::size_t index = 0; index < 128; ++index) {
        auto write = std::make_shared<m1tmc::PendingPacketWrite>();
        write->data = {static_cast<byte>(index)};

        require(queue.push(write), "Writes up to the count budget must be accepted.");
    }

    auto extra = std::make_shared<m1tmc::PendingPacketWrite>();
    extra->data = {byte{0xff}};

    require(!queue.push(extra) && !queue.can_push(0), "A full queue must reject new entries even when they have no payload bytes.");

    const auto first = queue.begin_write();

    require(first && first->data == vector<byte>{byte{0}}, "Rejection must preserve the oldest queued write.");

    queue.complete_write();

    require(queue.push(extra), "Completing a write must restore one queue slot.");

    queue.clear();
    auto large = std::make_shared<m1tmc::PendingPacketWrite>();
    large->data.resize(64 * 1024 * 1024);

    require(
        queue.push(large) &&
        !queue.can_push(1) &&
        !queue.push(extra),
        "The exact byte budget must be accepted and prevent further payload growth."
    );
    require(!queue.can_push(std::numeric_limits<std::size_t>::max()), "Byte-limit checks must not overflow for an oversized request.");

    queue.cancel(boost::asio::error::operation_aborted);

    require(queue.push(extra), "Cancellation must reset both byte and count accounting.");
}

void test_source_identity_order_and_outcomes() {
    PlayPacketEventSource source;
    PlayPacketEventSource other;
    auto first = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{1}}}, CLIENTBOUND);
    const auto second = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{0}}}, SERVERBOUND);
    const auto third = other.make_event(MinecraftPacket{0x7FFF, {byte{0xFF}}}, CLIENTBOUND);

    require(first.session_id == second.session_id && first.session_id != third.session_id, "Sessions must have separate identities.");
    require(
        first.sequence == 1 &&
        second.sequence == 2 &&
        third.sequence == 1,
        "Sequence must increase across both directions within each session."
    );
    require(
        first.timestamp_unix_us > 0 &&
        second.elapsed_us >= first.elapsed_us &&
        first.elapsed_us >= 0,
        "Events must have wall-clock and monotonic timing."
    );
    require(first.original.payload == vector<byte>{byte{1}, byte{1}} && !first.decode_error, "Known packets must retain their original bytes after validation.");
    require(!third.original.name && third.original.payload == vector<byte>{byte{0xFF}}, "Unknown packets must retain opaque bytes.");

    const auto malformed = source.make_event(MinecraftPacket{0x0A, {byte{4}}}, CLIENTBOUND);

    require(malformed.decode_error && malformed.original.payload == vector<byte>{byte{4}}, "Validation failures must remain inspectable with their original bytes.");
}

}

int main() {
    using namespace m1tmc::test::events;

    test_explicit_packet_provenance();
    test_login_transport_observation();
    test_early_transport_observation();
    test_configuration_transport_observation();
    test_replacement_completion_reasons();
    test_interception_write_receipts();
    test_write_queue_resource_limits();
    test_source_identity_order_and_outcomes();
    test_dispatcher_order_ownership_and_drain();
    test_slow_sink_does_not_block_publication_and_reports_loss();
    test_chunk_backlog_and_polling();
    test_byte_limit_and_sink_failure_isolation();
    test_concurrent_publishers_and_close();
}
