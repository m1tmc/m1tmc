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
    read_from_client();
}

void ProxySession::handle_client_write(const error_code& error, size_t transferred_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    server_to_client_byte_count += transferred_byte_count;
    read_from_server();
}

void ProxySession::forward_to_client(vector<byte> data) {
    queue_write(PacketDirection::ServerToClient, move(data), [this](const error_code& error, size_t count) { handle_client_write(error, count); });
}

void ProxySession::forward_to_server(vector<byte> data) {
    queue_write(PacketDirection::ClientToServer, move(data), [this](const error_code& error, size_t count) { handle_server_write(error, count); });
}

bool ProxySession::queue_write(PacketDirection direction, vector<byte> data, PacketWriteCompletion completion) {
    if (connection_closed) {
        return false;
    }
    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    const auto write = make_shared<PendingPacketWrite>(PendingPacketWrite{move(data), move(completion)});
    if (!queue.push(write)) {
        osyncstream(cout) << "Output queue is full; closing session.\n";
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

}
