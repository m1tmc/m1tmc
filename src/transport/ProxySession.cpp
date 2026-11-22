// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "protocol/ProtocolVersion.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <syncstream>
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
using std::expected;
using std::function;
using std::int32_t;
using std::invalid_argument;
using std::make_shared;
using std::move;
using std::optional;
using std::osyncstream;
using std::shared_ptr;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

ProxySession::ProxySession(tcp::socket client, io_context& context, UpstreamTarget target, ProxyMode mode, shared_ptr<PlayPacketEventDispatcher> events,
    shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts)
    : client_endpoint(move(client), context), server_endpoint(tcp::socket(context), context), interception_timer(context),
      protocol_timer(context), inactivity_timer(context), delay_rule_timer(context),
      timeouts(timeouts), upstream_target(move(target)), proxy_mode(mode),
      play_event_dispatcher(move(events)), agent_key_store(move(keys)) {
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
    arm_protocol_timeout(timeouts.connect, "connecting to the server");
    const shared_ptr<ProxySession> session = shared_from_this();
    server_endpoint.socket.async_connect(upstream_target.endpoint, [session](const error_code& error) { session->handle_server_connect(error); });
}

void ProxySession::handle_server_connect(const error_code& error) {
    if (connection_closed) {
        return;
    }
    if (error) {
        osyncstream(cout) << "[ERROR] [Connection] Could not connect to Minecraft server '" << upstream_target.host << "' on port " << upstream_target.port << ": " << error.message() << ". Check the server address, port and availability, then reconnect Minecraft.\n";
        close_connection();
        return;
    }

    osyncstream(cout) << "[INFO] [Connection] Server connection established | session=" << play_event_source.identity() << '\n';
    start_relay();
}

void ProxySession::start_relay() {
    update_protocol_timeout();
    last_activity = steady_clock::now();
    schedule_inactivity_timeout();
    read_from_source(PacketDirection::ClientToServer);
    read_from_source(PacketDirection::ServerToClient);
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

void ProxySession::arm_protocol_timeout(milliseconds timeout, string_view phase) {
    cancel_protocol_timeout();
    if (connection_closed) {
        return;
    }
    protocol_timer.expires_after(timeout);
    const uint64_t generation = protocol_timeout_generation;
    const shared_ptr<ProxySession> session = shared_from_this();
    protocol_timer.async_wait([session, generation, phase](const error_code& error) {
        if (error || session->connection_closed || generation != session->protocol_timeout_generation) {
            return;
        }
        osyncstream(cout) << "[WARN] [Connection] Session timed out while " << phase << ".\n";
        session->close_connection();
    });
}

void ProxySession::update_protocol_timeout() {
    if (connection_closed || connection_closing) {
        return;
    }
    if (!client_frame_inspection_enabled || !server_frame_inspection_enabled || (protocol_state == ProtocolState::Play && !configuration_restart_requested)) {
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
    arm_protocol_timeout(timeout, phase);
}

void ProxySession::set_protocol_state(ProtocolState state) {
    if (protocol_state != state) {
        clear_network_delay();
        ++protocol_generation;
    }
    protocol_state = state;
    update_protocol_timeout();
    publish_session_state();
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
            osyncstream(cout) << "[WARN] [Connection] Session timed out with no network activity.\n";
            session->close_connection();
            return;
        }
        session->schedule_inactivity_timeout();
    });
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
    if (connection_closing && !connection_closed && client_endpoint.queue.empty() && server_endpoint.queue.empty()) {
        close_connection();
    }
}

void ProxySession::stop() {
    close_connection();
}

void ProxySession::close_connection() {
    if (connection_closed) {
        return;
    }

    connection_closed = true;
    clear_network_delay();
    cancel_timer(delay_rule_timer);
    connection_closing = true;
    publish_session_state(true);
    cancel_protocol_timeout();
    cancel_timer(inactivity_timer);
    cancel_timer(client_endpoint.write_deadline);
    cancel_timer(server_endpoint.write_deadline);
    cancel_interception_timeout();
    client_frame_decoder.clear();
    server_frame_decoder.clear();
    initial_client_data_buffer = vector<byte>{};
    mutation_workspace.clear();
    if (fingerprint_collector) {
        fingerprint_collector->close_session(fingerprint_session);
    }
    auto completions = cancel_script_replacements("Session closed before replacement.");
    const function<void()> callback = move(closed_callback);
    optional<PlayPacketEvent> interception_closed;
    if (interception.head()) {
        const auto& head = *interception.head();
        interception_closed = play_event_source.make_interception_event(
            head.context, head.packet.identifier, head.sequence, "session_closed", interception.queued_frames(), interception.queued_bytes());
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
        publish_event(move(*interception_closed));
    }
    client_endpoint.queue.cancel(operation_aborted);
    server_endpoint.queue.cancel(operation_aborted);

    osyncstream(cout) << "[INFO] [Connection] Session closed. Client -> server: " << server_endpoint.written_bytes
                      << " bytes, server -> client: " << client_endpoint.written_bytes << " bytes | session=" << play_event_source.identity() << '\n';
    if (callback) {
        callback();
    }
}

bool ProxySession::is_closed() const {
    return connection_closed;
}

SessionSnapshot ProxySession::snapshot(uint64_t number) const {
    SessionSnapshot result;
    result.number = number;
    result.state = protocol_state;
    result.protocol = client_protocol_version;
    result.encrypted = agent_encryption_enabled;
    result.wire_encrypted = wire_encryption_started;
    result.ready = can_inject();
    result.compression_threshold = compression_threshold;
    result.client_bytes = server_endpoint.written_bytes;
    result.server_bytes = client_endpoint.written_bytes;
    result.inspecting = !connection_closed && !connection_closing && client_frame_inspection_enabled && server_frame_inspection_enabled;
    result.protocol_generation = protocol_generation;
    result.identity = play_event_source.identity();
    result.client_address = client_address;
    result.observation_sequence = last_observation_sequence;
    result.c2s_delay_ms = server_endpoint.delay.milliseconds;
    result.s2c_delay_ms = client_endpoint.delay.milliseconds;
    result.delayed_write_bytes = client_endpoint.queue.bytes() + server_endpoint.queue.bytes();
    result.delayed_writes = client_endpoint.queue.size() + server_endpoint.queue.size();
    result.world_sequence = entity_tracker ? entity_tracker->world_boundary_sequence() : 0;
    return result;
}

PacketHistorySnapshot ProxySession::history_snapshot(const PacketHistoryFilter& filter) const {
    if (!packet_history) {
        return {};
    }
    return packet_history->snapshot(filter);
}

EntityTargetSnapshot ProxySession::targeting_snapshot(std::string_view release) const {
    return entity_tracker ? entity_tracker->targeting_snapshot(release) : EntityTargetSnapshot{};
}

EntityViewpoint ProxySession::viewpoint_snapshot(std::int32_t id, std::uint64_t lifetime) const {
    if (!entity_tracker || connection_closed || connection_closing || protocol_state != ProtocolState::Play || !client_frame_inspection_enabled ||
        !server_frame_inspection_enabled) {
        EntityViewpoint unavailable;
        unavailable.sample.issue = "The POV connection is no longer live and inspectable";
        return unavailable;
    }
    auto result = entity_tracker->viewpoint_snapshot(id, lifetime);
    if (result.session != play_event_source.identity() || result.protocol_generation != protocol_generation || result.protocol != client_protocol_version) {
        result.sample.available = false;
        result.sample.issue = "The POV connection or protocol generation changed";
    }
    return result;
}

EntitySnapshot ProxySession::entity_snapshot(string_view filter, bool include_removed, std::size_t maximum_entries, std::span<const string> named_uuids) const {
    if (!entity_tracker) {
        return {};
    }
    return entity_tracker->snapshot(filter, include_removed, maximum_entries, named_uuids);
}

EntityHistorySnapshot ProxySession::entity_history_snapshot(int32_t id, uint64_t generation) const {
    if (!entity_tracker) {
        return {};
    }
    return entity_tracker->history(id, generation);
}

expected<PacketHistoryEntry, string> ProxySession::packet_snapshot(uint64_t sequence) const {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }
    optional<PacketHistoryEntry> packet;
    if (packet_history) {
        packet = packet_history->find(sequence);
    }
    if (!packet) {
        return unexpected("Raw packet is no longer retained or was skipped. Entity timeline metadata remains available.");
    }
    return *packet;
}

void ProxySession::enable_history() {
    if (!packet_history) {
        packet_history.emplace();
    }
    if (!entity_tracker) {
        entity_tracker.emplace();
    }
}

void ProxySession::set_closed_callback(function<void()> callback) {
    closed_callback = move(callback);
}

void ProxySession::set_packet_observer(PacketObserver observer) {
    if (observer) {
        packet_observer = make_shared<PacketObserver>(move(observer));
    } else {
        packet_observer.reset();
    }
}

void ProxySession::set_fingerprint_collector(shared_ptr<FingerprintCollector> collector, uint64_t session) {
    fingerprint_collector = move(collector);
    fingerprint_session = session;
}

void ProxySession::observe_fingerprint(const MinecraftFrame& frame) {
    if (!fingerprint_collector) {
        return;
    }
    FingerprintSource source;
    source.session = fingerprint_session;
    source.context = {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient};
    fingerprint_collector->record_frame(frame.packet_data, source);
}

void ProxySession::publish_session_state(bool closed) {
    if (play_event_dispatcher) {
        play_event_dispatcher->publish_session({play_event_source.identity(),
            {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer}, protocol_generation, closed});
    }
}

void ProxySession::publish_event(PlayPacketEvent event) {
    if (event.origin == PlayPacketOrigin::Received) {
        const auto received_at = event.original.context.direction == PacketDirection::ClientToServer ? client_received_at : server_received_at;
        if (received_at != std::chrono::steady_clock::time_point{}) {
            event.received_at = received_at;
        }
    }
    last_observation_sequence = std::max(last_observation_sequence, event.sequence);
    if (!event.protocol_generation) {
        event.protocol_generation = protocol_generation;
    }
    if (fingerprint_collector) {
        fingerprint_collector->record_play(event, fingerprint_session);
    }
    std::shared_ptr<const EntitySpatialBatch> entity_changes;
    if (entity_tracker) {
        if (play_event_dispatcher || (packet_observer && *packet_observer)) {
            entity_changes = entity_tracker->record_spatial(event);
        } else {
            entity_tracker->record(event);
        }
    }
    if (event.delivery && event.delivery->held_sequence) {
        last_interception_write = event.delivery;
    }
    if (event.interception) {
        last_interception_decision = event.interception;
        last_interception_decision->replacement.reset();
    }
    track_draft_send(draft_sends, event);
    if (packet_history && !event.delivery && !event.interception) {
        packet_history->record(event);
    }
    const shared_ptr<PacketObserver> observer = packet_observer;
    event.entities = std::move(entity_changes);
    if (observer && *observer) {
        if (play_event_dispatcher) {
            play_event_dispatcher->publish(event);
        }
        (*observer)(event);
        return;
    }
    if (play_event_dispatcher) {
        play_event_dispatcher->publish(move(event));
    }
}

bool ProxySession::can_inject() const {
    if (connection_closed || connection_closing || proxy_mode != ProxyMode::AgentIntercept || !agent_encryption_enabled || configuration_restart_requested) {
        return false;
    }
    return protocol_state == ProtocolState::Play && is_supported_interception_protocol(client_protocol_version.value_or(-1));
}

}
