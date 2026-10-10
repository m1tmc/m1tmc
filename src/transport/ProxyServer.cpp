#include "transport/ProxyServer.hpp"
#include "transport/ProxySession.hpp"
#include "control/ConsoleCommand.hpp"
#include "control/FingerprintInspection.hpp"
#include "research/FingerprintComparison.hpp"
#include <sstream>

#include <iostream>
#include <memory>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::string;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::make_shared;
using std::move;
using std::osyncstream;

ProxyServer::ProxyServer(
    io_context& input_output_context,
    const tcp::endpoint& listen_endpoint,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher,
    std::shared_ptr<AgentKeyStore> agent_key_store
) : input_output_context(input_output_context),
      acceptor(input_output_context, listen_endpoint),
      upstream_target(move(upstream_target)),
      proxy_mode(proxy_mode),
      play_packet_transform_config(move(play_packet_transform_config)),
      minecraft_session(move(minecraft_session)),
      play_event_dispatcher(move(play_event_dispatcher)),
      agent_key_store(move(agent_key_store)) {}

std::vector<SessionSnapshot> ProxyServer::session_snapshots() {
    prune_sessions();
    std::vector<SessionSnapshot> result;
    for (const auto& [number, weak_session] : sessions) {
        if (const auto session = weak_session.lock()) result.push_back(session->snapshot(number));
    }
    return result;
}

PacketHistorySnapshot ProxyServer::history_snapshot(std::uint64_t number, const PacketHistoryFilter& filter) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->history_snapshot(filter);
    }
    return {};
}

EntitySnapshot ProxyServer::entity_snapshot(std::uint64_t number, std::string_view filter, bool include_removed) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock(); session && !session->is_closed()) return session->entity_snapshot(filter, include_removed);
    return {};
}

EntityHistorySnapshot ProxyServer::entity_history_snapshot(std::uint64_t number, std::int32_t id, std::uint64_t generation) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock(); session && !session->is_closed()) return session->entity_history_snapshot(id, generation);
    return {};
}

FingerprintSnapshot ProxyServer::fingerprint_snapshot(uint64_t number) const {
    return fingerprint_collector ? fingerprint_collector->snapshot(number) : FingerprintSnapshot{};
}

FingerprintReport ProxyServer::fingerprint_report(uint64_t number) const {
    return analyze_fingerprint(fingerprint_snapshot(number));
}

expected<FingerprintEvidence, string> ProxyServer::fingerprint_evidence(uint64_t id) const {
    if (!fingerprint_collector) return unexpected("Fingerprint collection is disabled. Enable the console or TUI before connecting.");
    auto evidence = fingerprint_collector->find(id);
    if (!evidence) return unexpected("Fingerprint evidence is no longer retained or does not exist.");
    return move(*evidence);
}

InterceptionSnapshot ProxyServer::interception_snapshot(std::uint64_t number) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->interception_snapshot();
    }
    return {};
}

std::string ProxyServer::interception_command(std::uint64_t number, const ConsoleCommand& command) {
    switch (command.action) {
        case ConsoleAction::InterceptArm:
        case ConsoleAction::InterceptForward:
        case ConsoleAction::InterceptDrop:
        case ConsoleAction::InterceptEdit:
        case ConsoleAction::InterceptEditField:
        case ConsoleAction::InterceptReset:
        case ConsoleAction::InterceptCompare:
        case ConsoleAction::InterceptOff:
            break;
        default:
            return "Unsupported interception action.";
    }
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->execute_packet_command(command);
    }
    return "Session is no longer active or does not exist.";
}

DraftWorkspaceSnapshot ProxyServer::draft_snapshot(std::uint64_t number) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->draft_snapshot();
    }
    return {};
}

expected<PacketHistoryEntry, string> ProxyServer::packet_snapshot(uint64_t number, uint64_t sequence) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->packet_snapshot(sequence);
    }
    return unexpected("Session is no longer active. Timeline metadata cannot supply packet bytes.");
}

std::expected<std::uint64_t, std::string> ProxyServer::create_draft(std::uint64_t number, const PacketHistoryEntry& entry) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->create_draft(entry);
    }
    return std::unexpected("Session is no longer active.");
}

std::string ProxyServer::draft_command(std::uint64_t number, const DraftCommand& command) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock(); session && !session->is_closed()) return session->draft_command(command);
    }
    return "Session is no longer active.";
}

void ProxyServer::enable_history() {
    history_enabled = true;
    if (!fingerprint_collector) fingerprint_collector = make_shared<FingerprintCollector>();
}

expected<PacketMutationBatch, string> ProxyServer::generate_mutations(uint64_t number, uint64_t draft, const PacketMutationRecipe& recipe) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock(); session && !session->is_closed()) return session->generate_mutations(draft, recipe);
    return unexpected("Session is no longer active.");
}

expected<uint64_t, string> ProxyServer::stage_mutation(uint64_t number, std::string_view batch_id, std::size_t index) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock(); session && !session->is_closed()) return session->stage_mutation(batch_id, index);
    return unexpected("Session is no longer active.");
}

void ProxyServer::start() {
    osyncstream(cout) << "Listening on " << acceptor.local_endpoint().address().to_string() << ':' << acceptor.local_endpoint().port() << '\n';
    osyncstream(cout) << "Forwarding to " << upstream_target.host << ':' << upstream_target.port << " (" << upstream_target.endpoint.address().to_string() << ':' << upstream_target.endpoint.port() << ")\n";

    accept_client();
}

void ProxyServer::stop() {
    stopping = true;
    error_code ignored;
    acceptor.close(ignored);
    for (const auto& [number, weak_session] : sessions) {
        if (const auto session = weak_session.lock()) session->stop();
    }
    sessions.clear();
}

void ProxyServer::accept_client() {
    if (stopping) return;
    auto client_socket = make_shared<tcp::socket>(input_output_context);

    acceptor.async_accept(*client_socket, [this, client_socket](const error_code& error) {
        if (stopping) return;
        if (error) {
            osyncstream(cout) << "Client accept failed: " << error.message() << '\n';
            accept_client();
            return;
        }

        error_code endpoint_error;
        const auto client_endpoint = client_socket->remote_endpoint(endpoint_error);

        if (!endpoint_error) {
            osyncstream(cout) << "Client connected from " << client_endpoint.address().to_string() << ':' << client_endpoint.port() << '\n';
        }

        auto current_session = make_shared<ProxySession>(
            move(*client_socket),
            input_output_context,
            upstream_target,
            proxy_mode,
            play_packet_transform_config,
            minecraft_session,
            play_event_dispatcher,
            agent_key_store
        );
        prune_sessions();
        const auto number = next_session++;
        sessions.emplace(number, current_session);
        current_session->set_fingerprint_collector(fingerprint_collector, number);
        current_session->set_packet_observer([observer = packet_observer, number](const PlayPacketEvent& event) {
            if (*observer) (*observer)(number, event);
        });
        osyncstream(cout) << "Session " << number << " opened.\n";
        if (history_enabled) {
            current_session->enable_history();
        }
        current_session->connect_to_server();

        accept_client();
    });
}

void ProxyServer::prune_sessions() {
    std::erase_if(sessions, [](const auto& entry) {
        const auto session = entry.second.lock();
        return !session || session->is_closed();
    });
}

void ProxyServer::set_packet_observer(std::function<void(std::uint64_t, const PlayPacketEvent&)> observer) {
    *packet_observer = std::move(observer);
}

std::expected<void, std::string> ProxyServer::script_replace(std::uint64_t number, const MinecraftPacket& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock()) return session->arm_script_replacement(packet, direction, timeout_ms, std::move(completion));
    return std::unexpected("Session is no longer active or does not exist.");
}

void ProxyServer::cancel_script_replacement(std::uint64_t number) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock()) session->cancel_script_replacement();
}

std::expected<std::uint64_t, std::string> ProxyServer::script_send(std::uint64_t number, const MinecraftPacket& packet, PacketDirection direction) {
    const auto found = sessions.find(number);
    if (found != sessions.end()) if (const auto session = found->second.lock()) return session->queue_injected_packet(packet, direction);
    return std::unexpected("Session is no longer active or does not exist.");
}

std::string ProxyServer::execute_command(std::string_view text) {
    const auto command = parse_console_command(text);
    if (!command) {
        return command.error();
    }
    prune_sessions();
    if (command->action == ConsoleAction::FingerprintExport || command->action == ConsoleAction::FingerprintCompare) {
        const auto current = make_fingerprint_archive(fingerprint_snapshot(), command->session, upstream_target.host + ':' + to_string(upstream_target.port));
        if (!current) return current.error();
        if (command->action == ConsoleAction::FingerprintExport) {
            const auto saved = save_fingerprint_archive(command->file_path, *current);
            return saved ? "Saved fingerprint: " + to_string(current->snapshot.entries.size()) + " evidence rows and original packet samples. Nothing sent." : saved.error();
        }
        const auto baseline = load_fingerprint_archive(command->file_path);
        if (!baseline) return baseline.error();
        const auto comparison = compare_fingerprint_archives(*baseline, *current, command->baseline_session, command->session);
        return comparison ? describe_fingerprint_comparison(*comparison) : comparison.error();
    }
    if (command->action == ConsoleAction::FingerprintPacket) {
        const auto evidence = fingerprint_evidence(command->evidence_id);
        return evidence ? describe_fingerprint_packet(*evidence) : evidence.error();
    }
    if (command->action == ConsoleAction::Fingerprint || command->action == ConsoleAction::FingerprintEvidence) {
        const auto description = command->action == ConsoleAction::Fingerprint ? describe_fingerprint_report(fingerprint_report(command->session)) : describe_fingerprint(fingerprint_snapshot(command->session));
        return "Upstream: " + upstream_target.host + ':' + to_string(upstream_target.port) + '\n' + description;
    }
    if (command->action == ConsoleAction::Help) {
        return "mutate <session> <draft-id> field <path> <value,value,...> | mutate <session> <draft-id> field <path> boundaries | mutate <session> <draft-id> bytes <1..64 count> <seed> [offset]\nmutations <session> | inspect-mutation <session> <case-index> | draft-mutation <session> <case-index> | export-mutations <session> <path> | mutation-script <session> <path> (nothing sent; new preview replaces the previous session batch)\n" "sessions | send <session> <c2s|s2c> <packet-id> <hex-payload|-> | history <session> [<c2s|s2c> <packet-id>] | inspect <session> <sequence> | replay <session> <sequence> | help\ndraft <session> <sequence> | drafts <session> | show-draft <session> <draft-id> | set-field <session> <draft-id> <path>=<value> | edit-draft <session> <draft-id> <hex-payload|-> | send-draft <session> <draft-id> | delete-draft <session> <draft-id> | compare-draft <session> <draft-id> | reset-draft <session> <draft-id>\nintercept <session> <c2s|s2c> <packet-id> [timeout-ms] | held <session> | forward-held <session> <held-sequence> | drop-held <session> <held-sequence> | intercept-off <session>\nedit-held <session> <sequence> <hex-payload|-> | set-held-field <session> <sequence> <path>=<value> | reset-held <session> <sequence> | compare-held <session> <sequence>\nentities <session> [all|name-or-uuid-or-id] | entity-history <session> <entity-id> [generation]\nfingerprint [session] (passive findings, confidence and conflicts) | fingerprint-evidence [session] (retained original evidence, including closed Status sessions) | fingerprint-packet <evidence-id> (inspect its first original packet sample)\nfingerprint-export <session|all> <path> | fingerprint-compare <baseline-path> <session> [baseline-session] (quoted paths support spaces)";
    }
    if (command->action == ConsoleAction::Sessions) {
        std::ostringstream output;
        for (const auto& [number, weak_session] : sessions) {
            if (const auto session = weak_session.lock()) {
                output << number << (session->can_inject() ? " ready: encrypted Play, protocol 772" : " not ready for injection") << '\n';
            }
        }
        return sessions.empty() ? "No active sessions." : output.str();
    }
    const auto found = sessions.find(command->session);
    if (found != sessions.end()) {
        if (const auto session = found->second.lock()) {
            if (command->action != ConsoleAction::Send) {
                return session->execute_packet_command(*command);
            }
            return session->inject_packet(command->packet, command->direction);
        }
    }
    return "Session is no longer active or does not exist.";
}

}
