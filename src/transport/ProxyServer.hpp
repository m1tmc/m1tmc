#pragma once

#include "control/PacketMutation.hpp"

#include "control/PacketReplacement.hpp"

#include <functional>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include "auth/MinecraftSession.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/UpstreamTarget.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "agent/AgentKeyStore.hpp"
#include "control/SessionSnapshot.hpp"
#include "control/DraftWorkspace.hpp"
#include "control/InterceptionWorkspace.hpp"
#include "control/PacketHistory.hpp"
#include "research/EntityTracker.hpp"
#include "research/FingerprintCollector.hpp"
#include "research/FingerprintAnalysis.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"

#include <memory>
#include <map>
#include <string>
#include <string_view>
#include <cstdint>

namespace m1tmc {

class ProxySession;

class ProxyServer {
public:
    ProxyServer(
    boost::asio::io_context& input_output_context,
    const boost::asio::ip::tcp::endpoint& listen_endpoint,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher,
    std::shared_ptr<AgentKeyStore> agent_key_store
);
    InterceptionSnapshot interception_snapshot(std::uint64_t number);
    std::string interception_command(std::uint64_t number, const ConsoleCommand& command);
    std::expected<PacketHistoryEntry, std::string> packet_snapshot(std::uint64_t number, std::uint64_t sequence);
    void start();
    void stop();
    void enable_history();
    DraftWorkspaceSnapshot draft_snapshot(std::uint64_t number);
    std::expected<std::uint64_t, std::string> create_draft(std::uint64_t number, const PacketHistoryEntry& entry);
    std::string draft_command(std::uint64_t number, const DraftCommand& command);
    std::expected<PacketMutationBatch, std::string> generate_mutations(std::uint64_t number, std::uint64_t draft, const PacketMutationRecipe& recipe);
    std::expected<std::uint64_t, std::string> stage_mutation(std::uint64_t number, std::string_view batch_id, std::size_t index);
    std::vector<SessionSnapshot> session_snapshots();
    PacketHistorySnapshot history_snapshot(std::uint64_t number, const PacketHistoryFilter& filter);
    EntitySnapshot entity_snapshot(std::uint64_t number, std::string_view filter = {}, bool include_removed = false);
    EntityHistorySnapshot entity_history_snapshot(std::uint64_t number, std::int32_t id, std::uint64_t generation = 0);
    FingerprintSnapshot fingerprint_snapshot(std::uint64_t number = 0) const;
    FingerprintReport fingerprint_report(std::uint64_t number = 0) const;
    std::expected<FingerprintEvidence, std::string> fingerprint_evidence(std::uint64_t id) const;
    std::expected<std::uint64_t, std::string> script_send(std::uint64_t number, const MinecraftPacket& packet, PacketDirection direction);
    std::string execute_command(std::string_view command);

    std::expected<void, std::string> script_replace(std::uint64_t number, const MinecraftPacket& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion);
    void cancel_script_replacement(std::uint64_t number);
    void set_packet_observer(std::function<void(std::uint64_t, const PlayPacketEvent&)> observer);

private:
    using PacketObserver = std::function<void(std::uint64_t, const PlayPacketEvent&)>;
    std::shared_ptr<PacketObserver> packet_observer = std::make_shared<PacketObserver>();
    void accept_client();
    bool history_enabled = false;
    std::shared_ptr<FingerprintCollector> fingerprint_collector;
    bool stopping = false;
    void prune_sessions();

    std::map<std::uint64_t, std::weak_ptr<ProxySession>> sessions;
    std::uint64_t next_session = 1;

    boost::asio::io_context& input_output_context;
    boost::asio::ip::tcp::acceptor acceptor;
    UpstreamTarget upstream_target;
    ProxyMode proxy_mode;
    PlayPacketTransformConfig play_packet_transform_config;
    std::shared_ptr<const MinecraftSession> minecraft_session;
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher;
    std::shared_ptr<AgentKeyStore> agent_key_store;
};

}
