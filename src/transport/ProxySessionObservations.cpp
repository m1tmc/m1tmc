// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::make_shared;
using std::optional;
using std::shared_ptr;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::chrono::steady_clock;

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
    result.inspecting = !connection_closed &&
                        !connection_closing &&
                        client_frame_inspection_enabled &&
                        server_frame_inspection_enabled;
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

EntityTargetSnapshot ProxySession::targeting_snapshot(std::string_view release) const {
    return entity_tracker ? entity_tracker->targeting_snapshot(release) : EntityTargetSnapshot{};
}

EntityViewpoint ProxySession::viewpoint_snapshot(std::int32_t id, std::uint64_t lifetime, std::string_view release) const {
    if (!entity_tracker ||
        connection_closed ||
        connection_closing ||
        protocol_state != ProtocolState::Play ||
        !client_frame_inspection_enabled ||
        !server_frame_inspection_enabled) {
        EntityViewpoint unavailable;
        unavailable.sample.issue = "The POV connection is no longer live and inspectable";

        return unavailable;
    }

    auto result = entity_tracker->viewpoint_snapshot(id, lifetime, release);

    if (result.session != play_event_source.identity() ||
        result.protocol_generation != protocol_generation ||
        result.protocol != client_protocol_version) {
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

void ProxySession::enable_history() {
    if (!packet_history) {
        packet_history.emplace();
    }

    if (!entity_tracker) {
        entity_tracker.emplace();
    }
}

void ProxySession::set_packet_observer(PacketObserver observer) {
    if (observer) {
        packet_observer = make_shared<PacketObserver>(std::move(observer));
    } else {
        packet_observer.reset();
    }
}

void ProxySession::set_fingerprint_collector(shared_ptr<FingerprintCollector> collector, uint64_t session) {
    fingerprint_collector = std::move(collector);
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
        play_event_dispatcher->publish_session({
            play_event_source.identity(),
            {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer},
            protocol_generation,
            closed
        });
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
        play_event_dispatcher->publish(std::move(event));
    }
}

}
