// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "agent/AgentKeyReceiver.hpp"
#include "app/ConnectionObservations.hpp"
#include "app/EntityReferencePreparation.hpp"
#include "app/ProxySettings.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "control/ExperimentRunner.hpp"
#include "control/PacketCampaign.hpp"
#include "scripting/JavaScriptRuntime.hpp"
#include "transport/ProxyServer.hpp"

#include <boost/asio/steady_timer.hpp>

namespace m1tmc {

class ConnectionService {
public:
    using BlockObserver = std::function<void(std::uint64_t, const WorldBlockObservation&)>;

    explicit ConnectionService(ProxyOptions options = {});
    virtual ~ConnectionService();
    ConnectionService(const ConnectionService&) = delete;
    ConnectionService& operator=(const ConnectionService&) = delete;

    boost::asio::io_context& io_context() { return context; }
    std::expected<void, std::string> begin_start(const ProxySettings& settings);
    std::expected<void, std::string> begin_start(const ProxySettings& settings, PlayLogMode log);
    void stop_proxy();
    ProxyConnectionSnapshot snapshot() const { return connection_status; }
    std::vector<SessionSnapshot> session_snapshots() const;
    std::uint64_t next_session_number() const;
    std::vector<std::string> status_lines() const;
    std::vector<ConnectionStatusLine> status_report() const;

    std::expected<void, std::string> set_network_delay(const SessionSnapshot& binding, std::optional<std::uint64_t> c2s, std::optional<std::uint64_t> s2c, std::function<bool()> valid);
    void set_packet_observer(ProxyServer::PacketObserver observer);
    std::expected<std::uint64_t, std::string> send_packet_draft(std::uint64_t session, const PacketHistoryEntry& source, const std::vector<std::byte>& payload);
    DraftWorkspaceSnapshot draft_snapshot(std::uint64_t session) const;
    InterceptionSnapshot interception_snapshot(std::uint64_t session);
    std::string interception_command(std::uint64_t session, const InterceptionCommand& command);
    FingerprintSnapshot fingerprint_snapshot() const;

    void set_block_observer(BlockObserver observer);
    std::size_t pending_world_chunks() const;
    std::shared_ptr<const WorldSnapshot> world_snapshot(std::uint64_t session) const;
    std::shared_ptr<const WorldActivitySnapshot> world_activity_snapshot(const std::string& identity, std::uint64_t protocol_generation) const;

    void enable_entity_reference_preparation(EntityReferencePreparation::Generate generate = {});
    std::string entity_reference_release(std::uint64_t session) const;
    std::string entity_reference_status(std::uint64_t session) const;
    EntityTargetSnapshot targeting_snapshot(std::uint64_t session) const;
    EntitySnapshot entity_snapshot(std::uint64_t session, std::string_view filter = {}, bool include_removed = false, std::size_t maximum_entries = 50) const;
    EntityViewpoint viewpoint_snapshot(std::uint64_t session, std::int32_t id, std::uint64_t lifetime) const;
    EntityHistorySnapshot entity_history_snapshot(std::uint64_t session, std::int32_t id, std::uint64_t generation) const;
    std::optional<EntityAliasServer> entity_alias_server(std::uint64_t session) const;

    std::expected<void, std::string> arm_world_pick(std::uint64_t session, WorldPickBinding binding);
    std::expected<void, std::string> capture_world_corner(std::uint64_t session, std::uint64_t request, const WorldTargetResult& result, std::size_t expected_corners);
    void acknowledge_world_selections(std::uint64_t request, std::uint64_t through_sequence);
    void cancel_world_pick(std::uint64_t request, const std::string& reason);
    WorldPickSnapshot world_pick_snapshot();
    WorldInputStatus world_input_status(std::uint64_t session) const;

    std::expected<std::uint64_t, std::string> start_script(std::uint64_t session, std::string_view source, const ExperimentEventInvocation* event = nullptr, ExecutionPermission permission = {}, const ExperimentInputs& inputs = {});
    std::string stop_script(std::uint64_t run_id = 0);
    ExperimentSnapshot script_snapshot() const;
    std::vector<std::string> script_trace_snapshot() const { return script_trace; }
    std::expected<std::uint64_t, std::string> start_campaign(const SessionSnapshot& binding, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission);
    std::string stop_campaign(std::uint64_t run_id);
    PacketCampaignSnapshot campaign_snapshot() const;

    std::expected<std::uint64_t, std::string> arm_interception_rule(const SessionSnapshot& binding, std::string_view source, std::string name, ExecutionPermission permission);
    void disarm_interception_rule(const SessionSnapshot& binding, std::uint64_t id);
    std::vector<PacketReplacementSnapshot> interception_rules(std::uint64_t session);

protected:
    virtual void on_started() {}
    virtual void on_stopped() {}

    void prepare_listener(const UpstreamTarget& target, bool exclusive_capture);
    void start_agent();
    void start_events();
    void start_experiments();

    std::expected<std::uint64_t, std::string> accept_script(const SessionSnapshot& session, std::string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission = {}, const ExperimentInputs& inputs = {});
    std::expected<std::uint64_t, std::string> accept_campaign(std::uint64_t session, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission, bool replay_source);

    boost::asio::io_context context;
    ProxyOptions options;
    std::shared_ptr<PlayPacketCaptureWriter> capture;
    std::shared_ptr<AgentKeyStore> keys;
    std::shared_ptr<boost::asio::steady_timer> agent_key_deadline;
    std::unique_ptr<AgentKeyReceiver> agent;
    std::unique_ptr<ConnectionObservations> observations;
    std::unique_ptr<ProxyServer> proxy;
    std::vector<std::string> script_trace;
    ProgramAccess program_access;
    std::unique_ptr<ExperimentRunner> experiment;
    std::unique_ptr<PacketCampaignRunner> campaign;
    std::shared_ptr<JavaScriptRuntime> javascript;
    ProxyConnectionSnapshot connection_status;

private:
    std::expected<void, std::string> begin_start_with_log(const ProxySettings& settings, std::optional<PlayLogMode> log);
    void handle_resolved_target(const boost::system::error_code& error, const boost::asio::ip::tcp::resolver::results_type& targets, std::uint64_t generation);
    void start_interactive_listener(const UpstreamTarget& target);
    void fail_startup(std::string_view message, std::string_view detail = {});
    void start_capture(bool exclusive);
    void cancel_startup();

    void start_javascript();
    void stop_javascript();
    void report_javascript();
    void record_script_trace(const std::string& line);

    void configure_block_observer();
    void prepare_entity_references(const WorldBlockObservation& observed);
    std::string entity_reference_release(const WorldSnapshot& source) const;
    void advance_world_pick(WorldActivity& activity, const WorldPickSnapshot& current, std::chrono::steady_clock::time_point now);
    void finish_world_pick_disarm(WorldActivity& activity, const WorldPickSnapshot& current);

    bool handle_agent_input_status(const AgentInputStatus& status);
    AgentInputControl handle_agent_input(const AgentInput& input);
    void record_agent_input_presence(const AgentInput& input, const SessionSnapshot& owner);
    void advance_agent_pick(const AgentInput& input, const WorldPickSnapshot& pending, const std::shared_ptr<const WorldSnapshot>& source);

    ProxyServer::PacketObserver packet_observer;
    BlockObserver block_observer;

    PacketCampaignSnapshot retained_campaign;
    bool campaign_replay_source = true;

    std::function<void()> javascript_reporter;
    std::uint64_t javascript_generation = 0;

    std::unique_ptr<boost::asio::ip::tcp::resolver> resolver;
    std::unique_ptr<boost::asio::steady_timer> startup_deadline;
    std::uint64_t startup_generation = 0;

    std::unique_ptr<EntityReferencePreparation> entity_references;

    std::uint64_t pick_dispatcher_drops = 0;
    std::uint64_t pick_session = 0;
    AgentInputControl input_control;
    WorldPickSnapshot retained_pick;
    std::chrono::steady_clock::time_point input_lease_until{};

    struct InputStatusObservation {
        AgentInputStatus report;
        std::chrono::steady_clock::time_point contact{};
        std::chrono::steady_clock::time_point confirmed{};
        std::uint64_t protocol_generation = 0;
        std::uint64_t world_sequence = 0;
        std::uint64_t release_generation = 0;
    };

    std::map<std::string, InputStatusObservation> input_status;
};

}
