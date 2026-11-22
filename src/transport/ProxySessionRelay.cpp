// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/write.hpp>

#include <chrono>
#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::error::eof;
using boost::system::error_code;
using std::byte;
using std::cout;
using std::make_shared;
using std::move;
using std::nullopt;
using std::optional;
using std::osyncstream;
using std::shared_ptr;
using std::size_t;
using std::span;
using std::vector;
using std::weak_ptr;
using std::chrono::steady_clock;

void ProxySession::read_from_source(PacketDirection direction) {
    if (connection_closed || connection_closing) {
        return;
    }
    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& source = from_client ? client_endpoint : server_endpoint;
    auto& receive_buffer = from_client ? client_receive_buffer : server_receive_buffer;
    const shared_ptr<ProxySession> session = shared_from_this();
    source.socket.async_read_some(buffer(receive_buffer), [session, direction](const error_code& error, size_t count) {
        session->handle_read(direction, error, count);
    });
}

void ProxySession::handle_read(PacketDirection direction, const error_code& error, size_t received_byte_count) {
    if (connection_closed) {
        return;
    }
    if (error && error != eof) {
        close_connection();
        return;
    }
    if (error == eof) {
        begin_disconnect();
    }
    if (received_byte_count != 0) {
        last_activity = steady_clock::now();
        if (direction == PacketDirection::ClientToServer) {
            client_received_at = last_activity;
            process_client_data(span<const byte>(client_receive_buffer.data(), received_byte_count));
        } else {
            server_received_at = last_activity;
            process_server_data(span<const byte>(server_receive_buffer.data(), received_byte_count));
        }
    } else if (!error) {
        read_from_source(direction);
    }
    finish_disconnect();
}

void ProxySession::process_client_data(span<const byte> received_data) {
    if (protocol_state == ProtocolState::Handshake) {
        process_initial_client_handshake_data(received_data);
        return;
    }

    if (proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled) {
        auto transformed_data = process_agent_encrypted_data(received_data, PacketDirection::ClientToServer);

        if (!transformed_data) {
            return;
        }

        if (transformed_data->empty()) {
            read_from_source(PacketDirection::ClientToServer);
            return;
        }

        forward(PacketDirection::ClientToServer, move(*transformed_data));
        return;
    }

    const bool encryption_was_enabled = agent_encryption_enabled;
    inspect_received_data(received_data, PacketDirection::ClientToServer);

    if (connection_closed) {
        return;
    }

    if (proxy_mode == ProxyMode::AgentIntercept && !encryption_was_enabled && agent_encryption_enabled) {
        auto forwarded_data = process_client_encryption_boundary(received_data);
        if (forwarded_data) {
            forward(PacketDirection::ClientToServer, move(*forwarded_data));
        }
        return;
    }

    forward(PacketDirection::ClientToServer, vector<byte>(received_data.begin(), received_data.end()));
}

optional<vector<byte>> ProxySession::process_client_encryption_boundary(span<const byte> received_data) {
    const vector<byte> encrypted_tail = client_frame_decoder.take_buffered_data();
    if (encrypted_tail.empty()) {
        return vector<byte>(received_data.begin(), received_data.end());
    }
    if (encrypted_tail.size() > received_data.size()) {
        osyncstream(cout) << "[ERROR] [Forwarding] Agent encryption boundary is inconsistent.\n";
        close_connection();
        return nullopt;
    }

    osyncstream(cout) << "[INFO] [Forwarding] Agent encryption boundary contained " << encrypted_tail.size() << " trailing encrypted bytes.\n";
    const auto encrypted_output = process_agent_encrypted_data(encrypted_tail, PacketDirection::ClientToServer);
    if (!encrypted_output) {
        return nullopt;
    }

    const span<const byte> plaintext_prefix = received_data.first(received_data.size() - encrypted_tail.size());
    vector<byte> output;
    output.reserve(plaintext_prefix.size() + encrypted_output->size());
    output.insert(output.end(), plaintext_prefix.begin(), plaintext_prefix.end());
    output.insert(output.end(), encrypted_output->begin(), encrypted_output->end());
    return output;
}

void ProxySession::process_server_data(span<const byte> received_data) {
    if (proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled) {
        auto transformed_data = process_agent_encrypted_data(received_data, PacketDirection::ServerToClient);

        if (!transformed_data) {
            return;
        }

        if (transformed_data->empty()) {
            read_from_source(PacketDirection::ServerToClient);
            return;
        }

        forward(PacketDirection::ServerToClient, move(*transformed_data));
        return;
    }

    const bool relay_plaintext = proxy_mode == ProxyMode::Relay || proxy_mode == ProxyMode::AgentIntercept;
    if (!relay_plaintext && (protocol_state == ProtocolState::Login || protocol_state == ProtocolState::Configuration)) {
        auto forwarded_data = process_intercepted_data(received_data, PacketDirection::ServerToClient);
        if (!forwarded_data) {
            return;
        }
        if (forwarded_data->empty()) {
            read_from_source(PacketDirection::ServerToClient);
        } else {
            forward(PacketDirection::ServerToClient, move(*forwarded_data));
        }
        return;
    }

    inspect_received_data(received_data, PacketDirection::ServerToClient);
    forward(PacketDirection::ServerToClient, vector<byte>(received_data.begin(), received_data.end()));
}

void ProxySession::forward(PacketDirection direction, vector<byte> data) {
    const auto& output = outbound(direction);
    const bool read_ahead = output.delay.milliseconds || !output.queue.empty();
    PacketWriteCompletion resume_read;
    if (!read_ahead) {
        resume_read = [this, direction](const error_code& error, size_t) {
            if (!error) {
                read_from_source(direction);
            }
        };
    }
    if (queue_write(direction, move(data), move(resume_read)) && read_ahead) {
        read_from_source(direction);
    }
}

bool ProxySession::queue_write(PacketDirection direction, vector<byte> data, PacketWriteCompletion completion) {
    if (connection_closed) {
        return false;
    }
    refresh_network_delay();
    auto& output = outbound(direction);
    const auto milliseconds = output.delay.milliseconds;
    const auto write = make_shared<PendingPacketWrite>(PendingPacketWrite{move(data), move(completion)});
    if (milliseconds) {
        write->ready_at = steady_clock::now() + std::chrono::milliseconds(milliseconds);
    }
    if (!output.queue.push(write)) {
        if (server_endpoint.delay.milliseconds || client_endpoint.delay.milliseconds) {
            delay_error = "Output exceeded 128 writes or 64 MiB per direction during simulated delay. Session closed; waiting traffic discarded.";
        }
        osyncstream(cout) << "[ERROR] [Forwarding] Output queue exceeded 128 writes or 64 MiB per direction; closing session and discarding queued traffic.\n";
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
        osyncstream(cout) << "[WARN] [Forwarding] Socket write timed out; closing session.\n";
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
    finish_disconnect();
}

void ProxySession::release_delayed_writes(PacketDirection direction) {
    auto& output = outbound(direction);
    output.queue.release_waiting();
    cancel_timer(output.delay_timer);
    start_write(direction);
}

std::expected<void, std::string> ProxySession::set_network_delay(
    optional<std::uint64_t> c2s, optional<std::uint64_t> s2c, std::function<bool()> valid) {
    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return std::unexpected("Network Delay requires an established compatible encrypted Play session.");
    }
    if ((!c2s && !s2c) || c2s.value_or(0) > 10000 || s2c.value_or(0) > 10000 || !valid || !valid()) {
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
    if (delay_monitor_pending || connection_closed || (!server_endpoint.delay.milliseconds && !client_endpoint.delay.milliseconds)) {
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
