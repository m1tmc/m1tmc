// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxyServer.hpp"

#include "transport/ProxySession.hpp"

#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::int32_t;
using std::invalid_argument;
using std::make_shared;
using std::move;
using std::optional;
using std::osyncstream;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::weak_ptr;

ProxyServer::ProxyServer(io_context& context, const tcp::endpoint& listen_endpoint, UpstreamTarget target, ProxyMode mode,
    shared_ptr<PlayPacketEventDispatcher> events, shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts)
    : context(context), acceptor(context), target(move(target)), mode(mode), timeouts(timeouts), events(move(events)), keys(move(keys)) {
    acceptor.open(listen_endpoint.protocol());
#ifndef _WIN32
    acceptor.set_option(tcp::acceptor::reuse_address(true));
#endif
    acceptor.bind(listen_endpoint);
    acceptor.listen();
    if (!timeouts.valid()) {
        throw invalid_argument("Proxy timeouts must be positive.");
    }
}

ProxyServer::~ProxyServer() {
    stop();
}

shared_ptr<ProxySession> ProxyServer::active_session(uint64_t number) const {
    const auto found = sessions->find(number);
    if (found == sessions->end() || found->second->is_closed()) {
        return {};
    }
    return found->second;
}

shared_ptr<ProxySession> ProxyServer::active_session(const SessionSnapshot& binding) const {
    const auto session = active_session(binding.number);
    if (!session) {
        return {};
    }
    const auto current = session->snapshot(binding.number);
    if (current.identity != binding.identity || current.protocol_generation != binding.protocol_generation || current.protocol != binding.protocol ||
        current.state != binding.state) {
        return {};
    }
    return session;
}

vector<SessionSnapshot> ProxyServer::session_snapshots() const {
    vector<SessionSnapshot> result;
    result.reserve(sessions->size());
    for (const auto& [number, session] : *sessions) {
        if (!session->is_closed()) {
            result.push_back(session->snapshot(number));
        }
    }
    return result;
}

PacketHistorySnapshot ProxyServer::history_snapshot(uint64_t number, const PacketHistoryFilter& filter) const {
    const auto session = active_session(number);
    if (!session) {
        return {};
    }
    return session->history_snapshot(filter);
}

expected<PacketHistoryEntry, string> ProxyServer::packet_snapshot(uint64_t number, uint64_t sequence) const {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active. Timeline metadata cannot supply packet bytes.");
    }
    return session->packet_snapshot(sequence);
}

std::optional<EntityAliasServer> ProxyServer::entity_alias_server(uint64_t number) const {
    return active_session(number) ? std::optional<EntityAliasServer>{{target.host, target.port}} : std::nullopt;
}

EntityTargetSnapshot ProxyServer::targeting_snapshot(uint64_t number, std::string_view release) const {
    const auto session = active_session(number);
    return session ? session->targeting_snapshot(release) : EntityTargetSnapshot{};
}

EntityViewpoint ProxyServer::viewpoint_snapshot(uint64_t number, int32_t id, uint64_t lifetime) const {
    const auto session = active_session(number);
    if (session) {
        return session->viewpoint_snapshot(id, lifetime);
    }
    EntityViewpoint unavailable;
    unavailable.sample.issue = "The POV connection is no longer active";
    return unavailable;
}

EntitySnapshot ProxyServer::entity_snapshot(uint64_t number, string_view filter, bool include_removed, std::size_t maximum_entries, std::span<const string> named_uuids) const {
    const auto session = active_session(number);
    if (!session) {
        return {};
    }
    return session->entity_snapshot(filter, include_removed, maximum_entries, named_uuids);
}

EntityHistorySnapshot ProxyServer::entity_history_snapshot(uint64_t number, int32_t id, uint64_t generation) const {
    const auto session = active_session(number);
    if (!session) {
        return {};
    }
    return session->entity_history_snapshot(id, generation);
}

FingerprintSnapshot ProxyServer::fingerprint_snapshot(uint64_t number) const {
    if (!fingerprint_collector) {
        return {};
    }
    return fingerprint_collector->snapshot(number);
}

DraftWorkspaceSnapshot ProxyServer::draft_snapshot(uint64_t number) const {
    const auto session = active_session(number);
    if (!session) {
        return {};
    }
    return session->draft_snapshot();
}

expected<uint64_t, string> ProxyServer::create_draft(uint64_t number, const PacketHistoryEntry& entry) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->create_draft(entry);
}

expected<void, string> ProxyServer::change_draft(uint64_t number, const DraftCommand& command) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->change_draft(command);
}

expected<uint64_t, string> ProxyServer::send_draft(uint64_t number, uint64_t id) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->send_draft(id);
}

expected<uint64_t, string> ProxyServer::send_packet_draft(uint64_t number, const PacketHistoryEntry& source, const vector<std::byte>& payload) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    const auto created = session->create_draft(source);
    if (!created) {
        return unexpected(created.error());
    }
    const auto changed = session->change_draft({DraftAction::Edit, *created, payload});
    const auto sent = changed ? session->send_draft(*created) : expected<uint64_t, string>(unexpected(changed.error()));
    static_cast<void>(session->change_draft({DraftAction::Delete, *created, {}}));
    return sent;
}

expected<PacketMutationBatch, string> ProxyServer::generate_mutations(uint64_t number, uint64_t draft, const PacketMutationRecipe& recipe) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->generate_mutations(draft, recipe);
}

expected<uint64_t, string> ProxyServer::stage_mutation(uint64_t number, string_view batch_id, size_t index) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->stage_mutation(batch_id, index);
}

expected<PacketMutationBatch, string> ProxyServer::mutation_snapshot(uint64_t number, string_view batch_id) const {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active.");
    }
    return session->mutation_snapshot(batch_id);
}

InterceptionSnapshot ProxyServer::interception_snapshot(uint64_t number) {
    const auto session = active_session(number);
    if (!session) {
        return {};
    }
    return session->interception_snapshot();
}

string ProxyServer::interception_command(uint64_t number, const InterceptionCommand& command) {
    const auto session = active_session(number);
    if (!session) {
        return "Session is no longer active or does not exist.";
    }
    return session->interception_command(command);
}

expected<uint64_t, string> ProxyServer::script_send(uint64_t number, const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active or does not exist.");
    }
    return session->queue_injected_packet(packet, direction, replay_of);
}

expected<void, string> ProxyServer::script_replace(uint64_t number, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms,
    ReplacementCompletion completion, ExecutionPermission permission) {
    const auto session = active_session(number);
    if (!session) {
        return unexpected("Session is no longer active or does not exist.");
    }
    return session->arm_script_replacement(packet, direction, timeout_ms, move(completion), move(permission));
}

void ProxyServer::cancel_script_replacement(uint64_t number) {
    const auto session = active_session(number);
    if (session) {
        session->cancel_script_replacement();
    }
}

expected<uint64_t, string> ProxyServer::arm_interception_rule(const SessionSnapshot& binding, const PacketReplacementRequest& packet, PacketDirection direction,
    uint64_t timeout_ms, string name, ExecutionPermission permission) {
    const auto session = active_session(binding);
    if (!session) {
        return unexpected("Session or protocol generation changed; rule not armed.");
    }
    return session->arm_interception_rule(packet, direction, timeout_ms, move(name), move(permission));
}

void ProxyServer::disarm_interception_rule(const SessionSnapshot& binding, uint64_t id) {
    if (const auto session = active_session(binding)) {
        session->disarm_interception_rule(id);
    }
}

vector<PacketReplacementSnapshot> ProxyServer::interception_rules(uint64_t number) {
    const auto session = active_session(number);
    auto result = session ? session->interception_rules() : vector<PacketReplacementSnapshot>{};
    for (auto& rule : result) {
        rule.session = number;
    }
    return result;
}

void ProxyServer::enable_history() {
    if (history_enabled) {
        return;
    }
    history_enabled = true;
    fingerprint_collector = make_shared<FingerprintCollector>();
    for (const auto& [number, session] : *sessions) {
        session->enable_history();
        session->set_fingerprint_collector(fingerprint_collector, number);
    }
}

void ProxyServer::set_packet_observer(PacketObserver observer) {
    packet_observer = make_shared<PacketObserver>(move(observer));
    for (const auto& [number, session] : *sessions) {
        observe_session(number, session);
    }
}

void ProxyServer::set_session_closed_observer(SessionClosedObserver observer) {
    *session_closed_observer = move(observer);
}

void ProxyServer::observe_session(uint64_t number, const shared_ptr<ProxySession>& session) {
    const shared_ptr<PacketObserver> observer = packet_observer;
    if (!observer || !*observer) {
        session->set_packet_observer({});
        return;
    }
    session->set_packet_observer([observer, number](const PlayPacketEvent& event) { (*observer)(number, event); });
}

tcp::endpoint ProxyServer::listen_endpoint() const {
    return acceptor.local_endpoint();
}

void ProxyServer::start() {
    if (started || stopping) {
        return;
    }
    started = true;
    const auto endpoint = listen_endpoint();
    osyncstream(cout) << "[INFO] [Listener] Listening on " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
    osyncstream(cout) << "[INFO] [Listener] Forwarding to " << target.host << ':' << target.port << " (" << target.endpoint.address().to_string() << ':' << target.endpoint.port()
                      << ")\n";
    accept_client();
}

void ProxyServer::stop() {
    if (stopping) {
        return;
    }
    stopping = true;
    error_code ignored;
    acceptor.close(ignored);
    SessionMap closing_sessions = move(*sessions);
    sessions->clear();
    packet_observer.reset();
    const shared_ptr<SessionClosedObserver> observer_lifetime = session_closed_observer;
    for (const auto& [number, session] : closing_sessions) {
        session->stop();
    }
}

void ProxyServer::accept_client() {
    if (stopping) {
        return;
    }
    const auto client = make_shared<tcp::socket>(context);
    const weak_ptr<SessionMap> registry = sessions;
    acceptor.async_accept(*client, [server = this, registry, client](const error_code& error) {
        if (registry.expired()) {
            return;
        }
        server->handle_client_accept(move(*client), error);
    });
}

void ProxyServer::handle_client_accept(tcp::socket client, const error_code& error) {
    if (stopping) {
        return;
    }
    if (error) {
        osyncstream(cout) << "[ERROR] [Listener] Client accept failed: " << error.message() << '\n';
        accept_client();
        return;
    }

    if (sessions->size() >= MAXIMUM_ACTIVE_SESSIONS) {
        error_code ignored_error;
        client.close(ignored_error);
        osyncstream(cout) << "[WARN] [Listener] Active session limit reached; new connection rejected.\n";
        accept_client();
        return;
    }

    error_code endpoint_error;
    const tcp::endpoint endpoint = client.remote_endpoint(endpoint_error);
    if (!endpoint_error) {
        osyncstream(cout) << "[INFO] [Listener] Client connected from " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
    }

    const auto session = make_shared<ProxySession>(move(client), context, target, mode, events, keys, timeouts);
    const uint64_t number = next_session++;
    sessions->emplace(number, session);

    const weak_ptr<SessionMap> registry = sessions;
    const weak_ptr<SessionClosedObserver> closed_observer = session_closed_observer;
    session->set_closed_callback([registry, closed_observer, number, source = weak_ptr<ProxySession>(session), failures = delay_errors] {
        if (const auto closed = source.lock(); closed && !closed->network_delay_error().empty()) {
            if (failures->size() == 16) {
                failures->erase(failures->begin());
            }
            failures->push_back("Network Delay failure · connection " + std::to_string(number) + ": " + closed->network_delay_error());
        }
        if (const auto active_sessions = registry.lock()) {
            active_sessions->erase(number);
        }
        const auto observer = closed_observer.lock();
        if (observer && *observer) {
            const SessionClosedObserver callback = *observer;
            callback(number);
        }
    });
    observe_session(number, session);
    session->set_fingerprint_collector(fingerprint_collector, number);
    if (history_enabled) {
        session->enable_history();
    }

    osyncstream(cout) << "[INFO] [Listener] Session " << number << " opened.\n";
    session->connect_to_server();
    accept_client();
}

std::expected<void, string> ProxyServer::set_network_delay(const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) {
    const auto session = active_session(binding);
    if (!session) {
        return unexpected("Network Delay session or protocol generation changed.");
    }
    return session->set_network_delay(c2s, s2c, move(valid));
}

}
