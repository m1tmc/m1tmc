// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/MinecraftInterface.hpp"

#include "agent/AgentKeyStore.hpp"
#include "control/DraftWorkspace.hpp"
#include "control/EntityAliases.hpp"
#include "control/InterceptionWorkspace.hpp"
#include "control/PacketVariation.hpp"
#include "control/PacketReplacement.hpp"
#include "control/ProxyConnection.hpp"
#include "control/SessionSnapshot.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "research/EntityTracker.hpp"
#include "research/FingerprintCollector.hpp"
#include "research/ObservedViewpoint.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyPolicy.hpp"
#include "transport/UpstreamTarget.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/error_code.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

class ProxySession;

class ProxyServer {
public:
    using PacketObserver = std::function<void(std::uint64_t, const PlayPacketEvent&)>;
    using SessionClosedObserver = std::function<void(std::uint64_t)>;
    using SessionEndObserver = std::function<void(std::uint64_t, SessionEnd)>;

    ProxyServer(boost::asio::io_context& context, const boost::asio::ip::tcp::endpoint& listen_endpoint, UpstreamTarget target, ProxyMode mode, std::shared_ptr<PlayPacketEventDispatcher> events, std::shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts = {});
    ~ProxyServer();
    ProxyServer(const ProxyServer&) = delete;
    ProxyServer& operator=(const ProxyServer&) = delete;

    void start();
    void stop();
    boost::asio::ip::tcp::endpoint listen_endpoint() const;

    void enable_history();
    void set_packet_observer(PacketObserver observer);
    void set_session_closed_observer(SessionClosedObserver observer);
    void set_session_end_observer(SessionEndObserver observer);

    std::vector<SessionSnapshot> session_snapshots() const;
    const std::vector<std::string>& network_delay_errors() const { return *delay_errors; }
    std::uint64_t next_session_number() const { return next_session; }
    PacketHistorySnapshot history_snapshot(std::uint64_t number, const PacketHistoryFilter& filter) const;
    std::expected<PacketHistoryEntry, std::string> packet_snapshot(std::uint64_t number, std::uint64_t sequence) const;
    EntityTargetSnapshot targeting_snapshot(std::uint64_t number, std::string_view release = {}) const;
    EntityViewpoint viewpoint_snapshot(std::uint64_t number, std::int32_t id, std::uint64_t lifetime, std::string_view release = {}) const;
    EntitySnapshot entity_snapshot(std::uint64_t number, std::string_view filter = {}, bool include_removed = false, std::size_t maximum_entries = 50, std::span<const std::string> named_uuids = {}) const;
    std::optional<EntityAliasServer> entity_alias_server(std::uint64_t number) const;
    EntityHistorySnapshot entity_history_snapshot(std::uint64_t number, std::int32_t id, std::uint64_t generation = 0) const;
    FingerprintSnapshot fingerprint_snapshot(std::uint64_t number = 0) const;

    DraftWorkspaceSnapshot draft_snapshot(std::uint64_t number) const;
    std::expected<std::uint64_t, std::string> create_draft(std::uint64_t number, const PacketHistoryEntry& entry);
    std::expected<void, std::string> change_draft(std::uint64_t number, const DraftCommand& command);
    std::expected<std::uint64_t, std::string> send_draft(std::uint64_t number, std::uint64_t id);
    std::expected<std::uint64_t, std::string> send_packet_draft(std::uint64_t number, const PacketHistoryEntry& source, const std::vector<std::byte>& payload);
    std::expected<PacketVariantBatch, std::string> generate_variants(std::uint64_t number, std::uint64_t draft, const PacketVariationSettings& recipe);
    std::expected<std::uint64_t, std::string> stage_variant(std::uint64_t number, std::string_view batch_id, std::size_t index);
    std::expected<PacketVariantBatch, std::string> variant_snapshot(std::uint64_t number, std::string_view batch_id) const;

    InterceptionSnapshot interception_snapshot(std::uint64_t number);
    std::string interception_command(std::uint64_t number, const InterceptionCommand& command);

    std::expected<std::uint64_t, std::string> script_send(std::uint64_t number, const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of = {});
    std::expected<void, std::string> script_replace(std::uint64_t number, const PacketReplacementRequest& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion, ExecutionPermission permission = {});
    void cancel_script_replacement(std::uint64_t number);
    std::expected<std::uint64_t, std::string> arm_interception_rule(const SessionSnapshot& binding, const PacketReplacementRequest& packet, PacketDirection direction, std::uint64_t timeout_ms, std::string name, ExecutionPermission permission);
    void disarm_interception_rule(const SessionSnapshot& binding, std::uint64_t id);
    std::vector<PacketReplacementSnapshot> interception_rules(std::uint64_t number);

    std::expected<InterfaceReceipt, std::string> update_interface(const SessionSnapshot& binding, const InterfaceRequest& request);
    std::expected<void, std::string> set_network_delay(const SessionSnapshot& binding, std::optional<std::uint64_t> c2s, std::optional<std::uint64_t> s2c, std::function<bool()> valid);

private:
    static constexpr std::size_t MAXIMUM_ACTIVE_SESSIONS = 64;

    using SessionMap = std::map<std::uint64_t, std::shared_ptr<ProxySession>>;

    std::shared_ptr<ProxySession> active_session(std::uint64_t number) const;
    std::shared_ptr<ProxySession> active_session(const SessionSnapshot& binding) const;

    void accept_client();
    void handle_client_accept(boost::asio::ip::tcp::socket client, const boost::system::error_code& error);
    void observe_session(std::uint64_t number, const std::shared_ptr<ProxySession>& session);

    boost::asio::io_context& context;
    boost::asio::ip::tcp::acceptor acceptor;
    UpstreamTarget target;
    ProxyMode mode;
    ProxyTimeouts timeouts;
    std::shared_ptr<PlayPacketEventDispatcher> events;
    std::shared_ptr<AgentKeyStore> keys;

    std::shared_ptr<SessionMap> sessions = std::make_shared<SessionMap>();
    std::shared_ptr<PacketObserver> packet_observer = std::make_shared<PacketObserver>();
    std::shared_ptr<SessionEndObserver> session_closed_observer = std::make_shared<SessionEndObserver>();
    std::shared_ptr<FingerprintCollector> fingerprint_collector;
    std::shared_ptr<std::vector<std::string>> delay_errors = std::make_shared<std::vector<std::string>>();

    std::uint64_t next_session = 1;
    bool history_enabled = false;
    bool started = false;
    bool stopping = false;
};

}
