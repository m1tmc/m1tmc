#include "transport/ProxyServer.hpp"
#include "transport/ProxySession.hpp"

#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::make_shared;
using std::move;
using std::osyncstream;
using std::shared_ptr;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::weak_ptr;

ProxyServer::ProxyServer(io_context& context, const tcp::endpoint& listen_endpoint, UpstreamTarget target, ProxyMode mode, PlayPacketTransformConfig transforms, shared_ptr<PlayPacketEventDispatcher> events, shared_ptr<AgentKeyStore> keys)
    : context(context), acceptor(context, listen_endpoint), target(move(target)), mode(mode), transforms(move(transforms)), events(move(events)), keys(move(keys)) {}

ProxyServer::~ProxyServer() {
    stop();
}

shared_ptr<ProxySession> ProxyServer::active_session(uint64_t number) const {
    const auto found = sessions->find(number);
    if (found == sessions->end() || found->second->is_closed()) return {};
    return found->second;
}

vector<SessionSnapshot> ProxyServer::session_snapshots() const {
    vector<SessionSnapshot> result;
    for (const auto& [number, session] : *sessions) {
        if (!session->is_closed()) result.push_back(session->snapshot(number));
    }
    return result;
}

PacketHistorySnapshot ProxyServer::history_snapshot(uint64_t number, const PacketHistoryFilter& filter) const {
    const auto session = active_session(number);
    if (!session) return {};
    return session->history_snapshot(filter);
}

expected<PacketHistoryEntry, string> ProxyServer::packet_snapshot(uint64_t number, uint64_t sequence) const {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active. Timeline metadata cannot supply packet bytes.");
    return session->packet_snapshot(sequence);
}

EntitySnapshot ProxyServer::entity_snapshot(uint64_t number, string_view filter, bool include_removed) const {
    const auto session = active_session(number);
    if (!session) return {};
    return session->entity_snapshot(filter, include_removed);
}

EntityHistorySnapshot ProxyServer::entity_history_snapshot(uint64_t number, std::int32_t id, uint64_t generation) const {
    const auto session = active_session(number);
    if (!session) return {};
    return session->entity_history_snapshot(id, generation);
}

FingerprintSnapshot ProxyServer::fingerprint_snapshot(uint64_t number) const {
    if (!fingerprint_collector) return {};
    return fingerprint_collector->snapshot(number);
}

DraftWorkspaceSnapshot ProxyServer::draft_snapshot(uint64_t number) const {
    const auto session = active_session(number);
    if (!session) return {};
    return session->draft_snapshot();
}

expected<uint64_t, string> ProxyServer::create_draft(uint64_t number, const PacketHistoryEntry& entry) {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active.");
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

expected<PacketMutationBatch, string> ProxyServer::generate_mutations(uint64_t number, uint64_t draft, const PacketMutationRecipe& recipe) {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active.");
    return session->generate_mutations(draft, recipe);
}

expected<uint64_t, string> ProxyServer::stage_mutation(uint64_t number, string_view batch_id, std::size_t index) {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active.");
    return session->stage_mutation(batch_id, index);
}

InterceptionSnapshot ProxyServer::interception_snapshot(uint64_t number) {
    const auto session = active_session(number);
    if (!session) return {};
    return session->interception_snapshot();
}

string ProxyServer::interception_command(uint64_t number, const InterceptionCommand& command) {
    const auto session = active_session(number);
    if (!session) return "Session is no longer active or does not exist.";
    return session->interception_command(command);
}

expected<uint64_t, string> ProxyServer::script_send(uint64_t number, const MinecraftPacket& packet, PacketDirection direction) {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active or does not exist.");
    return session->queue_injected_packet(packet, direction);
}

expected<void, string> ProxyServer::script_replace(uint64_t number, const MinecraftPacket& packet, PacketDirection direction, uint64_t timeout_ms, ReplacementCompletion completion) {
    const auto session = active_session(number);
    if (!session) return unexpected("Session is no longer active or does not exist.");
    return session->arm_script_replacement(packet, direction, timeout_ms, move(completion));
}

void ProxyServer::cancel_script_replacement(uint64_t number) {
    if (const auto session = active_session(number)) session->cancel_script_replacement();
}

void ProxyServer::enable_history() {
    if (history_enabled) return;
    history_enabled = true;
    fingerprint_collector = make_shared<FingerprintCollector>();
    for (const auto& [number, session] : *sessions) {
        session->enable_history();
        session->set_fingerprint_collector(fingerprint_collector, number);
    }
}

void ProxyServer::set_packet_observer(PacketObserver observer) {
    *packet_observer = move(observer);
}

tcp::endpoint ProxyServer::listen_endpoint() const {
    return acceptor.local_endpoint();
}

void ProxyServer::start() {
    const auto endpoint = listen_endpoint();
    osyncstream(cout) << "Listening on " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
    osyncstream(cout) << "Forwarding to " << target.host << ':' << target.port << " (" << target.endpoint.address().to_string() << ':' << target.endpoint.port() << ")\n";
    accept_client();
}

void ProxyServer::stop() {
    if (stopping) return;
    stopping = true;
    error_code ignored;
    acceptor.close(ignored);
    auto closing = move(*sessions);
    sessions->clear();
    for (const auto& [number, session] : closing) session->stop();
    *packet_observer = {};
}

void ProxyServer::accept_client() {
    if (stopping) return;
    auto client_socket = make_shared<tcp::socket>(context);
    acceptor.async_accept(*client_socket, [this, registry = weak_ptr<SessionMap>(sessions), client_socket](const error_code& error) {
        if (registry.expired() || stopping) return;
        if (error) {
            osyncstream(cout) << "Client accept failed: " << error.message() << '\n';
            accept_client();
            return;
        }
        error_code endpoint_error;
        const auto endpoint = client_socket->remote_endpoint(endpoint_error);
        if (!endpoint_error) osyncstream(cout) << "Client connected from " << endpoint.address().to_string() << ':' << endpoint.port() << '\n';
        auto session = make_shared<ProxySession>(move(*client_socket), context, target, mode, transforms, events, keys);
        const auto number = next_session++;
        sessions->emplace(number, session);
        session->set_closed_callback([registry, number] {
            if (const auto live = registry.lock()) live->erase(number);
        });
        session->set_fingerprint_collector(fingerprint_collector, number);
        session->set_packet_observer([observer = packet_observer, number](const PlayPacketEvent& event) {
            if (*observer) (*observer)(number, event);
        });
        if (history_enabled) session->enable_history();
        osyncstream(cout) << "Session " << number << " opened.\n";
        session->connect_to_server();
        accept_client();
    });
}

}
