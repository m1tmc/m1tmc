#include "transport/ProxySession.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <boost/asio/error.hpp>

#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::error::operation_aborted;
using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::function;
using std::int32_t;
using std::move;
using std::optional;
using std::osyncstream;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

ProxySession::ProxySession(tcp::socket client, io_context& context, UpstreamTarget target, ProxyMode mode,
    PlayPacketTransformConfig transforms, shared_ptr<PlayPacketEventDispatcher> events, shared_ptr<AgentKeyStore> keys)
    : client_socket(move(client)), server_socket(context), interception_timer(context), upstream_target(move(target)),
      proxy_mode(mode), play_packet_transform_config(move(transforms)), play_event_dispatcher(move(events)), agent_key_store(move(keys)) {}

void ProxySession::connect_to_server() {
    if (connection_closed) {
        return;
    }
    const shared_ptr<ProxySession> session = shared_from_this();
    server_socket.async_connect(upstream_target.endpoint, [session](const error_code& error) {
        session->handle_server_connect(error);
    });
}

void ProxySession::handle_server_connect(const error_code& error) {
    if (connection_closed) {
        return;
    }
    if (error) {
        osyncstream(cout) << "Server connection failed: " << error.message() << '\n';
        close_connection();
        return;
    }

    osyncstream(cout) << "Server connection established.\n";
    start_relay();
}

void ProxySession::start_relay() {
    read_from_client();
    read_from_server();
}

void ProxySession::stop() {
    close_connection();
}

void ProxySession::close_connection() {
    if (connection_closed) {
        return;
    }

    connection_closed = true;
    mutation_workspace.clear();
    if (fingerprint_collector) {
        fingerprint_collector->close_session(fingerprint_session);
    }
    script_replacement.cancel();
    if (replacement_completion) {
        auto completion = move(replacement_completion);
        completion(unexpected("Session closed before replacement."));
    }
    cancel_interception_timeout();
    if (interception.head()) {
        const auto& head = *interception.head();
        publish_event(play_event_source.make_interception_event(head.context, head.packet.identifier, head.sequence, "session_closed", interception.queued_frames(), interception.queued_bytes()));
    }
    interception.clear();
    client_writes.cancel(operation_aborted);
    server_writes.cancel(operation_aborted);

    error_code ignored_error;
    client_socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    client_socket.close(ignored_error);
    server_socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    server_socket.close(ignored_error);

    osyncstream(cout) << "Session closed. Client -> server: " << client_to_server_byte_count
                     << " bytes, server -> client: " << server_to_client_byte_count << " bytes.\n";
    const function<void()> callback = move(closed_callback);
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
    result.ready = can_inject();
    result.compression_threshold = compression_threshold;
    result.client_bytes = client_to_server_byte_count;
    result.server_bytes = server_to_client_byte_count;
    result.inspecting = client_frame_inspection_enabled && server_frame_inspection_enabled;
    return result;
}

PacketHistorySnapshot ProxySession::history_snapshot(const PacketHistoryFilter& filter) const {
    if (!packet_history) {
        return {};
    }
    return packet_history->snapshot(filter);
}

EntitySnapshot ProxySession::entity_snapshot(string_view filter, bool include_removed) const {
    if (!entity_tracker) {
        return {};
    }
    return entity_tracker->snapshot(filter, include_removed);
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

void ProxySession::set_packet_observer(function<void(const PlayPacketEvent&)> observer) {
    packet_observer = move(observer);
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

void ProxySession::publish_event(PlayPacketEvent event) {
    if (fingerprint_collector) {
        fingerprint_collector->record_play(event, fingerprint_session);
    }
    if (entity_tracker) {
        entity_tracker->record(event);
    }
    if (packet_observer) {
        packet_observer(event);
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
    if (play_event_dispatcher) {
        play_event_dispatcher->publish(move(event));
    }
}

bool ProxySession::can_inject() const {
    if (connection_closed || proxy_mode != ProxyMode::AgentIntercept || !agent_encryption_enabled) {
        return false;
    }
    return protocol_state == ProtocolState::Play && client_protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
}

expected<uint64_t, string> ProxySession::queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of, optional<uint64_t> draft_id) {
    if (!can_inject()) {
        return unexpected("Injection requires an active encrypted protocol-772 Play session.");
    }
    if (interception.blocks(direction)) {
        return unexpected("Injection blocked while a packet is held in this direction; forward or drop it first.");
    }
    const PacketContext context{*client_protocol_version, protocol_state, direction};
    auto frame = encode_injected_packet(packet, context, compression_threshold);
    if (!frame) {
        return unexpected(frame.error());
    }
    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    if (!queue.can_push(frame->size())) {
        return unexpected("Injection rejected: output queue is full.");
    }
    auto& cipher = direction == PacketDirection::ClientToServer ? agent_server_encryptor : agent_client_encryptor;
    auto encrypted = cipher->process(*frame);
    if (!encrypted) {
        close_connection();
        return unexpected("Injection encryption failed; session closed.");
    }
    auto event = play_event_source.make_event(packet, context, play_packet_transform_config, false);
    event.injected = true;
    event.replay_of = replay_of;
    event.draft_id = draft_id;
    const auto send_sequence = event.sequence;
    publish_event(move(event));
    queue_write(direction, move(*encrypted), [this, context, identifier = packet.identifier, send_sequence](const error_code& error, size_t count) {
        auto& byte_count = context.direction == PacketDirection::ClientToServer ? client_to_server_byte_count : server_to_client_byte_count;
        byte_count += count;
        publish_event(play_event_source.make_delivery_event(send_sequence, context, identifier, !error, error ? error.message() : ""));
    });
    return send_sequence;
}

}
