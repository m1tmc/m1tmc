// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "protocol/ProtocolVersion.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::steady_timer;
using boost::asio::error::operation_aborted;
using boost::asio::ip::tcp;
using boost::system::error_code;
using boost::system::system_error;
using std::byte;
using std::cout;
using std::function;
using std::invalid_argument;
using std::optional;
using std::shared_ptr;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

ProxySession::ProxySession(tcp::socket client, io_context& context, UpstreamTarget target, ProxyMode mode, shared_ptr<PlayPacketEventDispatcher> events, shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts)
    : client_endpoint(std::move(client), context),
      server_endpoint(tcp::socket(context), context),
      interception_timer(context),
      protocol_timer(context),
      inactivity_timer(context),
      delay_rule_timer(context),
      timeouts(timeouts),
      upstream_target(std::move(target)),
      proxy_mode(mode),
      play_event_dispatcher(std::move(events)),
      agent_key_store(std::move(keys)) {
    if (!timeouts.valid()) {
        throw invalid_argument("Proxy timeouts must be positive.");
    }

    error_code error;
    const auto endpoint = client_endpoint.socket.remote_endpoint(error);

    if (!error) {
        const auto address = endpoint.address().to_string();
        client_address = (endpoint.address().is_v6() ? "[" + address + "]" : address) + ":" + std::to_string(endpoint.port());
    }
}

void ProxySession::connect_to_server() {
    if (connection_started || connection_closed) {
        return;
    }

    connection_started = true;
    arm_protocol_timeout(timeouts.connect, "connecting to the server", SessionEnd::DestinationUnavailable);
    const shared_ptr<ProxySession> session = shared_from_this();
    server_endpoint.socket.async_connect(upstream_target.endpoint, [session](const error_code& error) { session->handle_server_connect(error); });
}

void ProxySession::stop() {
    close_connection();
}

bool ProxySession::is_closed() const {
    return connection_closed;
}

void ProxySession::set_closed_callback(function<void()> callback) {
    closed_callback = std::move(callback);
}

bool ProxySession::can_inject() const {
    if (connection_closed ||
        connection_closing ||
        proxy_mode != ProxyMode::AgentIntercept ||
        !agent_encryption_enabled ||
        configuration_restart_requested) {
        return false;
    }

    return protocol_state == ProtocolState::Play && is_supported_interception_protocol(client_protocol_version.value_or(-1));
}

void ProxySession::handle_server_connect(const error_code& error) {
    if (connection_closed) {
        return;
    }

    if (error) {
        SynchronizedOutput(cout) << "[ERROR] [Connection] Could not connect to Minecraft server '" << upstream_target.host << "' on port " << upstream_target.port << ": " << error.message() << ". Check the server address, port and availability, then reconnect Minecraft.\n";
        close_connection(SessionEnd::DestinationUnavailable);
        return;
    }

    SynchronizedOutput(cout) << "[INFO] [Connection] Server connection established | session=" << play_event_source.identity() << '\n';
    start_relay();
}

void ProxySession::start_relay() {
    update_protocol_timeout();
    last_activity = steady_clock::now();
    schedule_inactivity_timeout();
    read_from_source(PacketDirection::ClientToServer);
    read_from_source(PacketDirection::ServerToClient);
}

void ProxySession::begin_disconnect() {
    if (connection_closed || connection_closing) {
        return;
    }

    if (server_endpoint.delay.milliseconds || client_endpoint.delay.milliseconds) {
        close_connection();
        return;
    }

    connection_closing = true;
    arm_protocol_timeout(timeouts.write, "draining queued writes");
    cancel_timer(inactivity_timer);
    cancel_interception_timeout();
}

void ProxySession::finish_disconnect() {
    if (connection_closing &&
        !connection_closed &&
        client_endpoint.queue.empty() &&
        server_endpoint.queue.empty()) {
        close_connection();
    }
}

void ProxySession::close_connection(SessionEnd reason) {
    if (connection_closed) {
        return;
    }

    connection_closed = true;
    session_end = protocol_state == ProtocolState::Status ? SessionEnd::None : reason;
    clear_network_delay();
    cancel_timer(delay_rule_timer);
    connection_closing = true;

    cancel_protocol_timeout();
    cancel_timer(inactivity_timer);
    cancel_timer(client_endpoint.write_deadline);
    cancel_timer(server_endpoint.write_deadline);
    cancel_interception_timeout();

    client_frame_decoder.clear();
    server_frame_decoder.clear();
    initial_client_data_buffer = vector<byte>{};
    variation_workspace.clear();

    if (fingerprint_collector) {
        fingerprint_collector->close_session(fingerprint_session);
    }

    auto completions = cancel_script_replacements("Session closed before replacement.");
    const function<void()> callback = std::move(closed_callback);
    optional<PlayPacketEvent> interception_closed;

    if (interception.head()) {
        const auto& head = *interception.head();
        interception_closed = play_event_source.make_interception_event(head.context, head.packet.identifier, head.sequence, "session_closed", interception.queued_frames(), interception.queued_bytes());
    }

    interception.clear();

    error_code ignored_error;
    client_endpoint.socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    client_endpoint.socket.close(ignored_error);
    server_endpoint.socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    server_endpoint.socket.close(ignored_error);

    if (agent_key_store) {
        agent_key_store->forget_session(play_event_source.identity());
    }

    agent_client_decryptor.reset();
    server_endpoint.encryptor.reset();
    agent_server_decryptor.reset();
    client_endpoint.encryptor.reset();

    for (auto& completion : completions) {
        completion(unexpected("Session closed before replacement."));
    }

    if (interception_closed) {
        publish_event(std::move(*interception_closed));
    }

    client_endpoint.queue.cancel(operation_aborted);
    server_endpoint.queue.cancel(operation_aborted);

    SynchronizedOutput(cout) << "[INFO] [Connection] Session closed. Client -> server: " << server_endpoint.written_bytes
                      << " bytes, server -> client: " << client_endpoint.written_bytes << " bytes | session=" << play_event_source.identity() << '\n';
    if (callback) {
        callback();
    }
}

void ProxySession::cancel_timer(steady_timer& timer) {
    try {
        timer.cancel();
    } catch (const system_error&) {
    }
}

void ProxySession::cancel_protocol_timeout() {
    ++protocol_timeout_generation;
    cancel_timer(protocol_timer);
}

void ProxySession::arm_protocol_timeout(milliseconds timeout, string_view phase, SessionEnd reason) {
    cancel_protocol_timeout();

    if (connection_closed) {
        return;
    }

    protocol_timer.expires_after(timeout);
    const uint64_t generation = protocol_timeout_generation;
    const shared_ptr<ProxySession> session = shared_from_this();
    protocol_timer.async_wait([session, generation, phase, reason](const error_code& error) {
        if (error || session->connection_closed || generation != session->protocol_timeout_generation) {
            return;
        }

        SynchronizedOutput(cout) << "[WARN] [Connection] Session timed out while " << phase << ".\n";
        session->close_connection(reason);
    });
}

void ProxySession::update_protocol_timeout() {
    if (connection_closed || connection_closing) {
        return;
    }

    if (!client_frame_inspection_enabled ||
        !server_frame_inspection_enabled ||
        (protocol_state == ProtocolState::Play && !configuration_restart_requested)) {
        cancel_protocol_timeout();
        return;
    }

    milliseconds timeout;
    string_view phase;

    switch (protocol_state) {
        case ProtocolState::Handshake:
            timeout = timeouts.handshake;
            phase = "waiting for the Handshake";
            break;
        case ProtocolState::Status:
            timeout = timeouts.status;
            phase = "waiting for Status completion";
            break;
        case ProtocolState::Login:
            timeout = timeouts.login;
            phase = "logging in";
            break;
        case ProtocolState::Configuration:
        case ProtocolState::Play:
            timeout = timeouts.configuration;
            phase = "configuring the session";
            break;
    }

    arm_protocol_timeout(timeout, phase, protocol_state == ProtocolState::Login ? SessionEnd::LoginTimedOut : SessionEnd::Disconnected);
}

void ProxySession::set_protocol_state(ProtocolState state) {
    if (protocol_state != state) {
        clear_network_delay();
        ++protocol_generation;
    }

    protocol_state = state;
    update_protocol_timeout();
}

void ProxySession::schedule_inactivity_timeout() {
    if (connection_closed || connection_closing) {
        return;
    }

    inactivity_timer.expires_at(last_activity + timeouts.inactivity);
    const shared_ptr<ProxySession> session = shared_from_this();
    inactivity_timer.async_wait([session](const error_code& error) {
        if (error || session->connection_closed || session->connection_closing) {
            return;
        }

        if (steady_clock::now() - session->last_activity >= session->timeouts.inactivity) {
            SynchronizedOutput(cout) << "[WARN] [Connection] Session timed out with no network activity.\n";
            session->close_connection();
            return;
        }

        session->schedule_inactivity_timeout();
    });
}

}
