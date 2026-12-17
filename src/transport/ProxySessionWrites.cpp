// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>

#include <chrono>
#include <iostream>
#include <utility>

namespace m1tmc {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::system::error_code;
using std::byte;
using std::cout;
using std::expected;
using std::int32_t;
using std::make_shared;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::weak_ptr;
using std::chrono::steady_clock;

expected<void, string> ProxySession::queue_packet_write(PlayPacketEvent event, vector<byte> data) {
    const PacketContext context = event.original.context;
    const int32_t identifier = event.original.identifier;
    const uint64_t sequence = event.sequence;
    optional<uint64_t> held_sequence;

    if (event.interception) {
        held_sequence = event.interception->held_sequence;
    }

    const bool queued = queue_write(context.direction, std::move(data), [this, context, identifier, sequence, held_sequence](const error_code& error, size_t) {
        string error_message;

        if (error) {
            error_message = error.message();
        }

        publish_event(play_event_source.make_delivery_event(sequence, context, identifier, !error, std::move(error_message), held_sequence));
    });

    if (!queued) {
        return unexpected("Packet write rejected; session closed.");
    }

    publish_event(std::move(event));

    if (connection_closed) {
        return unexpected("Session closed before packet write completed.");
    }

    return {};
}

bool ProxySession::queue_write(PacketDirection direction, vector<byte> data, PacketWriteCompletion completion) {
    if (connection_closed) {
        return false;
    }

    refresh_network_delay();
    auto& output = outbound(direction);
    const auto milliseconds = output.delay.milliseconds;
    const auto write = make_shared<PendingPacketWrite>(PendingPacketWrite{std::move(data), std::move(completion)});

    if (milliseconds) {
        write->ready_at = steady_clock::now() + std::chrono::milliseconds(milliseconds);
    }

    if (!output.queue.push(write)) {
        if (server_endpoint.delay.milliseconds || client_endpoint.delay.milliseconds) {
            delay_error = "Output exceeded 128 writes or 64 MiB per direction during simulated delay. Session closed; waiting traffic discarded.";
        }

        SynchronizedOutput(cout) << "[ERROR] [Forwarding] Output queue exceeded 128 writes or 64 MiB per direction; closing session and discarding queued traffic.\n";
        close_connection();

        return false;
    }

    start_write(direction);

    return true;
}

void ProxySession::start_write(PacketDirection direction) {
    if (connection_closed) {
        return;
    }

    auto& output = outbound(direction);

    if (output.queue.empty()) {
        return;
    }

    const auto ready_at = output.queue.ready_at();

    if (ready_at > steady_clock::now()) {
        if (output.delay_timer.expiry() != ready_at) {
            output.delay_timer.expires_at(ready_at);
            output.delay_timer.async_wait([session = shared_from_this(), direction](const error_code& error) {
                if (!error) {
                    session->refresh_network_delay();
                    session->start_write(direction);
                }
            });
        }

        return;
    }

    const auto pending_write = output.queue.begin_write();

    if (!pending_write) {
        return;
    }

    const shared_ptr<ProxySession> session = shared_from_this();
    output.write_deadline.expires_after(timeouts.write);
    output.write_deadline.async_wait([session, direction, pending = weak_ptr<PendingPacketWrite>(pending_write)](const error_code& error) {
        if (error || session->connection_closed || !session->outbound(direction).queue.is_writing(pending.lock())) {
            return;
        }

        SynchronizedOutput(cout) << "[WARN] [Forwarding] Socket write timed out; closing session.\n";
        session->close_connection();
    });
    async_write(output.socket, buffer(pending_write->data), [session, direction, pending_write](const error_code& error, size_t count) {
        session->handle_write_completion(direction, pending_write, error, count);
    });
}

void ProxySession::handle_write_completion(PacketDirection direction, const shared_ptr<PendingPacketWrite>& write, const error_code& error, size_t count) {
    if (connection_closed) {
        return;
    }

    auto& output = outbound(direction);
    output.queue.complete_write();
    cancel_timer(output.write_deadline);

    if (count != 0) {
        last_activity = steady_clock::now();
        output.written_bytes += count;
    }

    if (write->completion) {
        write->completion(error, count);
    }

    if (error) {
        close_connection();
        return;
    }

    start_write(direction);
    flush_interface_cleanup();
    finish_disconnect();
}

std::expected<void, std::string> ProxySession::set_network_delay(optional<std::uint64_t> c2s, optional<std::uint64_t> s2c, std::function<bool()> valid) {
    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return std::unexpected("Network Delay requires an established compatible encrypted Play session.");
    }

    if ((!c2s && !s2c) ||
        c2s.value_or(0) > 10000 ||
        s2c.value_or(0) > 10000 ||
        !valid ||
        !valid()) {
        return std::unexpected("Network Delay requires selected directions, 0..10000 ms and a live Workflow permission.");
    }

    if (c2s) {
        const bool changed = server_endpoint.delay.milliseconds != *c2s;
        server_endpoint.delay = {*c2s, *c2s ? valid : std::function<bool()>{}};

        if (changed) {
            release_delayed_writes(PacketDirection::ClientToServer);
        }
    }

    if (s2c) {
        const bool changed = client_endpoint.delay.milliseconds != *s2c;
        client_endpoint.delay = {*s2c, *s2c ? valid : std::function<bool()>{}};

        if (changed) {
            release_delayed_writes(PacketDirection::ServerToClient);
        }
    }

    monitor_network_delay();

    return {};
}

void ProxySession::release_delayed_writes(PacketDirection direction) {
    auto& output = outbound(direction);
    output.queue.release_waiting();
    cancel_timer(output.delay_timer);
    start_write(direction);
}

void ProxySession::clear_network_delay() {
    if (!server_endpoint.delay.milliseconds && !client_endpoint.delay.milliseconds) {
        return;
    }

    server_endpoint.delay = {};
    client_endpoint.delay = {};
    server_endpoint.queue.release_waiting();
    client_endpoint.queue.release_waiting();
    cancel_timer(server_endpoint.delay_timer);
    cancel_timer(client_endpoint.delay_timer);
    start_write(PacketDirection::ClientToServer);
    start_write(PacketDirection::ServerToClient);
}

void ProxySession::refresh_network_delay() {
    if (!server_endpoint.delay.milliseconds && !client_endpoint.delay.milliseconds) {
        return;
    }

    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        clear_network_delay();
        return;
    }

    if (server_endpoint.delay.milliseconds && !server_endpoint.delay.valid()) {
        server_endpoint.delay = {};
        release_delayed_writes(PacketDirection::ClientToServer);
    }

    if (client_endpoint.delay.milliseconds && !client_endpoint.delay.valid()) {
        client_endpoint.delay = {};
        release_delayed_writes(PacketDirection::ServerToClient);
    }
}

void ProxySession::monitor_network_delay() {
    if (delay_monitor_pending ||
        connection_closed ||
        (!server_endpoint.delay.milliseconds && !client_endpoint.delay.milliseconds)) {
        return;
    }

    delay_monitor_pending = true;
    delay_rule_timer.expires_after(std::chrono::milliseconds(25));
    delay_rule_timer.async_wait([session = shared_from_this()](const error_code& error) {
        session->delay_monitor_pending = false;

        if (!error && !session->connection_closed) {
            session->refresh_network_delay();
            session->monitor_network_delay();
        }
    });
}

}
