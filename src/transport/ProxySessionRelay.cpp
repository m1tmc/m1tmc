// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>

#include <chrono>
#include <iostream>
#include <utility>

namespace m1tmc {

using boost::asio::buffer;
using boost::asio::error::eof;
using boost::system::error_code;
using std::byte;
using std::cout;
using std::nullopt;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::span;
using std::vector;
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

        forward(PacketDirection::ClientToServer, std::move(*transformed_data));
        return;
    }

    const bool encryption_was_enabled = agent_encryption_enabled;
    inspect_received_data(received_data, PacketDirection::ClientToServer);

    if (connection_closed) {
        return;
    }

    if (proxy_mode == ProxyMode::AgentIntercept &&
        !encryption_was_enabled &&
        agent_encryption_enabled) {
        auto forwarded_data = process_client_encryption_boundary(received_data);

        if (forwarded_data) {
            forward(PacketDirection::ClientToServer, std::move(*forwarded_data));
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
        SynchronizedOutput(cout) << "[ERROR] [Forwarding] Agent encryption boundary is inconsistent.\n";
        close_connection();

        return nullopt;
    }

    SynchronizedOutput(cout) << "[INFO] [Forwarding] Agent encryption boundary contained " << encrypted_tail.size() << " trailing encrypted bytes.\n";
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

        forward(PacketDirection::ServerToClient, std::move(*transformed_data));
        return;
    }

    const bool relay_plaintext = proxy_mode == ProxyMode::Relay || proxy_mode == ProxyMode::AgentIntercept;

    if (!relay_plaintext &&
        (protocol_state == ProtocolState::Login || protocol_state == ProtocolState::Configuration)) {
        auto forwarded_data = process_intercepted_data(received_data, PacketDirection::ServerToClient);

        if (!forwarded_data) {
            return;
        }

        if (forwarded_data->empty()) {
            read_from_source(PacketDirection::ServerToClient);
        } else {
            forward(PacketDirection::ServerToClient, std::move(*forwarded_data));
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

    if (queue_write(direction, std::move(data), std::move(resume_read)) && read_ahead) {
        read_from_source(direction);
    }
}

}
