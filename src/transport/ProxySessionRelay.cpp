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
using boost::asio::ip::tcp;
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

void ProxySession::read_from_client() {
    if (connection_closed || connection_closing) {
        return;
    }
    const shared_ptr<ProxySession> session = shared_from_this();

    client_socket.async_read_some(
        buffer(client_receive_buffer), [session](const error_code& error, size_t count) { session->handle_client_read(error, count); });
}

void ProxySession::read_from_server() {
    if (connection_closed || connection_closing) {
        return;
    }
    const shared_ptr<ProxySession> session = shared_from_this();

    server_socket.async_read_some(
        buffer(server_receive_buffer), [session](const error_code& error, size_t count) { session->handle_server_read(error, count); });
}

void ProxySession::handle_client_read(const error_code& error, size_t received_byte_count) {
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
        client_received_at = last_activity;
        process_client_data(span<const byte>(client_receive_buffer.data(), received_byte_count));
    } else if (!error) {
        read_from_client();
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
            read_from_client();
            return;
        }

        forward_to_server(move(*transformed_data));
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
            forward_to_server(move(*forwarded_data));
        }
        return;
    }

    forward_to_server(vector<byte>(received_data.begin(), received_data.end()));
}

optional<vector<byte>> ProxySession::process_client_encryption_boundary(span<const byte> received_data) {
    const vector<byte> encrypted_tail = client_frame_decoder.take_buffered_data();
    if (encrypted_tail.empty()) {
        return vector<byte>(received_data.begin(), received_data.end());
    }
    if (encrypted_tail.size() > received_data.size()) {
        osyncstream(cout) << "Agent encryption boundary is inconsistent.\n";
        close_connection();
        return nullopt;
    }

    osyncstream(cout) << "Agent encryption boundary contained " << encrypted_tail.size() << " trailing encrypted bytes.\n";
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

void ProxySession::handle_server_read(const error_code& error, size_t received_byte_count) {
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
        server_received_at = last_activity;
        process_server_data(span<const byte>(server_receive_buffer.data(), received_byte_count));
    } else if (!error) {
        read_from_server();
    }
    finish_disconnect();
}

void ProxySession::process_server_data(span<const byte> received_data) {
    if (proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled) {
        auto transformed_data = process_agent_encrypted_data(received_data, PacketDirection::ServerToClient);

        if (!transformed_data) {
            return;
        }

        if (transformed_data->empty()) {
            read_from_server();
            return;
        }

        forward_to_client(move(*transformed_data));

        return;
    }

    if (proxy_mode == ProxyMode::Relay || proxy_mode == ProxyMode::AgentIntercept) {
        inspect_received_data(received_data, PacketDirection::ServerToClient);
        forward_to_client(vector<byte>(received_data.begin(), received_data.end()));
        return;
    }

    if (protocol_state == ProtocolState::Login || protocol_state == ProtocolState::Configuration) {
        auto forwarded_data = process_intercepted_data(received_data, PacketDirection::ServerToClient);
        if (!forwarded_data) {
            return;
        }
        if (forwarded_data->empty()) {
            read_from_server();
        } else {
            forward_to_client(move(*forwarded_data));
        }
        return;
    }

    inspect_received_data(received_data, PacketDirection::ServerToClient);
    forward_to_client(vector<byte>(received_data.begin(), received_data.end()));
}

void ProxySession::handle_server_write(const error_code& error, size_t transferred_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    client_to_server_byte_count += transferred_byte_count;
}

void ProxySession::handle_client_write(const error_code& error, size_t transferred_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    server_to_client_byte_count += transferred_byte_count;
}

void ProxySession::forward_to_client(vector<byte> data) {
    const bool read_ahead = s2c_delay.milliseconds || !client_writes.empty();
    if (queue_write(PacketDirection::ServerToClient, move(data), [this, read_ahead](const error_code& error, size_t count) {
            handle_client_write(error, count);
            if (!read_ahead && !error) {
                read_from_server();
            }
        }) && read_ahead) {
        read_from_server();
    }
}

void ProxySession::forward_to_server(vector<byte> data) {
    const bool read_ahead = c2s_delay.milliseconds || !server_writes.empty();
    if (queue_write(PacketDirection::ClientToServer, move(data), [this, read_ahead](const error_code& error, size_t count) {
            handle_server_write(error, count);
            if (!read_ahead && !error) {
                read_from_client();
            }
        }) && read_ahead) {
        read_from_client();
    }
}

bool ProxySession::queue_write(PacketDirection direction, vector<byte> data, PacketWriteCompletion completion) {
    if (connection_closed) {
        return false;
    }
    refresh_network_delay();
    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    const auto milliseconds = direction == PacketDirection::ClientToServer ? c2s_delay.milliseconds : s2c_delay.milliseconds;
    const auto write = make_shared<PendingPacketWrite>(PendingPacketWrite{move(data), move(completion)});
    if (milliseconds) {
        write->ready_at = steady_clock::now() + std::chrono::milliseconds(milliseconds);
    }
    if (!queue.push(write)) {
        if (c2s_delay.milliseconds || s2c_delay.milliseconds) {
            delay_error = "Output exceeded 128 writes or 64 MiB per direction during simulated delay. Session closed; waiting traffic discarded.";
        }
        osyncstream(cout) << "Output queue exceeded 128 writes or 64 MiB per direction; closing session and discarding queued traffic.\n";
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
    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    auto& delay_timer = direction == PacketDirection::ClientToServer ? server_delay_timer : client_delay_timer;
    if (!queue.empty() && queue.ready_at() > steady_clock::now()) {
        if (delay_timer.expiry() != queue.ready_at()) {
            delay_timer.expires_at(queue.ready_at());
            delay_timer.async_wait([session = shared_from_this(), direction](const error_code& error) {
                if (!error) {
                    session->refresh_network_delay();
                    session->start_write(direction);
                }
            });
        }
        return;
    }
    const shared_ptr<PendingPacketWrite> write = queue.begin_write();
    if (!write) {
        return;
    }
    const shared_ptr<ProxySession> session = shared_from_this();
    tcp::socket& socket = direction == PacketDirection::ClientToServer ? server_socket : client_socket;
    auto& timer = direction == PacketDirection::ClientToServer ? server_write_timer : client_write_timer;
    timer.expires_after(timeouts.write);
    timer.async_wait([session, direction, pending = weak_ptr<PendingPacketWrite>(write)](const error_code& error) {
        const PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? session->server_writes : session->client_writes;
        if (error || session->connection_closed || !queue.is_writing(pending.lock())) {
            return;
        }
        osyncstream(cout) << "Socket write timed out; closing session.\n";
        session->close_connection();
    });
    async_write(socket, buffer(write->data),
        [session, direction, write](const error_code& error, size_t count) { session->handle_write_completion(direction, write, error, count); });
}

void ProxySession::handle_write_completion(PacketDirection direction, const shared_ptr<PendingPacketWrite>& write, const error_code& error, size_t count) {
    if (connection_closed) {
        return;
    }

    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    queue.complete_write();
    auto& timer = direction == PacketDirection::ClientToServer ? server_write_timer : client_write_timer;
    cancel_timer(timer);
    if (count != 0) {
        last_activity = steady_clock::now();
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

std::expected<void, std::string> ProxySession::set_network_delay(
    optional<std::uint64_t> c2s, optional<std::uint64_t> s2c, std::function<bool()> valid) {
    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return std::unexpected("Network Delay requires an established compatible encrypted Play session.");
    }
    if ((!c2s && !s2c) || c2s.value_or(0) > 10000 || s2c.value_or(0) > 10000 || !valid || !valid()) {
        return std::unexpected("Network Delay requires selected directions, 0..10000 ms and a live Workflow permission.");
    }
    if (c2s) {
        const bool changed = c2s_delay.milliseconds != *c2s;
        c2s_delay = {*c2s, *c2s ? valid : std::function<bool()>{}};
        if (changed) {
            server_writes.release_waiting();
            cancel_timer(server_delay_timer);
            start_write(PacketDirection::ClientToServer);
        }
    }
    if (s2c) {
        const bool changed = s2c_delay.milliseconds != *s2c;
        s2c_delay = {*s2c, *s2c ? valid : std::function<bool()>{}};
        if (changed) {
            client_writes.release_waiting();
            cancel_timer(client_delay_timer);
            start_write(PacketDirection::ServerToClient);
        }
    }
    monitor_network_delay();
    return {};
}

void ProxySession::clear_network_delay() {
    if (!c2s_delay.milliseconds && !s2c_delay.milliseconds) {
        return;
    }
    c2s_delay = {};
    s2c_delay = {};
    server_writes.release_waiting();
    client_writes.release_waiting();
    cancel_timer(server_delay_timer);
    cancel_timer(client_delay_timer);
    start_write(PacketDirection::ClientToServer);
    start_write(PacketDirection::ServerToClient);
}

void ProxySession::refresh_network_delay() {
    if (!c2s_delay.milliseconds && !s2c_delay.milliseconds) {
        return;
    }
    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        clear_network_delay();
        return;
    }
    if (c2s_delay.milliseconds && !c2s_delay.valid()) {
        c2s_delay = {};
        server_writes.release_waiting();
        cancel_timer(server_delay_timer);
        start_write(PacketDirection::ClientToServer);
    }
    if (s2c_delay.milliseconds && !s2c_delay.valid()) {
        s2c_delay = {};
        client_writes.release_waiting();
        cancel_timer(client_delay_timer);
        start_write(PacketDirection::ServerToClient);
    }
}

void ProxySession::monitor_network_delay() {
    if (delay_monitor_pending || connection_closed || (!c2s_delay.milliseconds && !s2c_delay.milliseconds)) {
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
