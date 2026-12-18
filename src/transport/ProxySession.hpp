// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "agent/AgentKeyStore.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "control/DraftWorkspace.hpp"
#include "control/MinecraftInterface.hpp"
#include "control/InterceptionWorkspace.hpp"
#include "control/PacketVariationWorkspace.hpp"
#include "control/PacketDraftStore.hpp"
#include "control/PacketHistory.hpp"
#include "control/PacketInterception.hpp"
#include "control/PacketReplacement.hpp"
#include "control/ProxyConnection.hpp"
#include "control/SessionSnapshot.hpp"
#include "crypto/Crypto.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/PacketContext.hpp"
#include "research/EntityTracker.hpp"
#include "research/FingerprintCollector.hpp"
#include "research/ObservedViewpoint.hpp"
#include "transport/PacketWriteQueue.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyPolicy.hpp"
#include "transport/UpstreamTarget.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc {

struct EncryptionResponsePacket;

class ProxySession : public std::enable_shared_from_this<ProxySession> {
public:
    using PacketObserver = std::function<void(const PlayPacketEvent&)>;

    ProxySession(boost::asio::ip::tcp::socket client, boost::asio::io_context& context, UpstreamTarget target, ProxyMode mode, std::shared_ptr<PlayPacketEventDispatcher> events, std::shared_ptr<AgentKeyStore> keys, ProxyTimeouts timeouts = {});
    void connect_to_server();
    void stop();
    bool is_closed() const;
    SessionEnd close_reason() const { return session_end; }
    void set_closed_callback(std::function<void()> callback);

    void enable_history();
    void set_packet_observer(PacketObserver observer);
    void set_fingerprint_collector(std::shared_ptr<FingerprintCollector> collector, std::uint64_t session);

    SessionSnapshot snapshot(std::uint64_t number) const;
    PacketHistorySnapshot history_snapshot(const PacketHistoryFilter& filter) const;
    std::expected<PacketHistoryEntry, std::string> packet_snapshot(std::uint64_t sequence) const;
    EntityTargetSnapshot targeting_snapshot(std::string_view release = {}) const;
    EntityViewpoint viewpoint_snapshot(std::int32_t id, std::uint64_t lifetime, std::string_view release = {}) const;
    EntitySnapshot entity_snapshot(std::string_view filter = {}, bool include_removed = false, std::size_t maximum_entries = 50, std::span<const std::string> named_uuids = {}) const;
    EntityHistorySnapshot entity_history_snapshot(std::int32_t id, std::uint64_t generation = 0) const;

    bool can_inject() const;
    std::expected<InterfaceReceipt, std::string> update_interface(const InterfaceRequest& request);
    DraftWorkspaceSnapshot draft_snapshot() const;
    std::expected<std::uint64_t, std::string> create_draft(const PacketHistoryEntry& entry);
    std::expected<void, std::string> change_draft(const DraftCommand& command);
    std::expected<std::uint64_t, std::string> send_draft(std::uint64_t id);
    std::expected<PacketVariantBatch, std::string> generate_variants(std::uint64_t draft, const PacketVariationSettings& recipe);
    std::expected<std::uint64_t, std::string> stage_variant(std::string_view batch_id, std::size_t index);
    std::expected<PacketVariantBatch, std::string> variant_snapshot(std::string_view batch_id) const;
    std::expected<std::uint64_t, std::string> queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of = std::nullopt, std::optional<std::uint64_t> draft_id = std::nullopt);

    InterceptionSnapshot interception_snapshot();
    std::string interception_command(const InterceptionCommand& command);

    std::expected<void, std::string> arm_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion, ExecutionPermission permission = {});
    void cancel_script_replacement();
    std::expected<std::uint64_t, std::string> arm_interception_rule(const PacketReplacementRequest& packet, PacketDirection direction, std::uint64_t timeout_ms, std::string name, ExecutionPermission permission);
    void disarm_interception_rule(std::uint64_t id);
    std::vector<PacketReplacementSnapshot> interception_rules();

    std::expected<void, std::string> set_network_delay(std::optional<std::uint64_t> c2s, std::optional<std::uint64_t> s2c, std::function<bool()> valid);
    const std::string& network_delay_error() const { return delay_error; }

private:
    friend struct ProxySessionTestAccess;

    static constexpr std::size_t RELAY_BUFFER_SIZE = MINECRAFT_READ_BUFFER_BYTES;
    static constexpr std::size_t MAXIMUM_INITIAL_HANDSHAKE_PACKET_SIZE = 2 * 1024;

    enum class InterceptionRelease { Forward, Drop, Disable, Timeout };

    struct DelayRule {
        std::uint64_t milliseconds = 0;
        std::function<bool()> valid;
    };

    struct Endpoint {
        Endpoint(boost::asio::ip::tcp::socket&& socket, boost::asio::io_context& context)
            : socket(std::move(socket)),
              write_deadline(context),
              delay_timer(context) {
        }

        boost::asio::ip::tcp::socket socket;
        PacketWriteQueue queue;
        boost::asio::steady_timer write_deadline;
        boost::asio::steady_timer delay_timer;
        DelayRule delay;
        std::optional<AesCfb8Cipher> encryptor;
        std::uint64_t written_bytes = 0;
    };

    struct ScriptReplacement {
        PacketReplacement packet;
        ReplacementCompletion completion;
        PacketReplacementSnapshot view;
        bool managed = false;
    };

    Endpoint& outbound(PacketDirection direction) {
        return direction == PacketDirection::ClientToServer ? server_endpoint : client_endpoint;
    }

    void handle_server_connect(const boost::system::error_code& error);
    void start_relay();
    void begin_disconnect();
    void finish_disconnect();
    void close_connection(SessionEnd reason = SessionEnd::Disconnected);

    static void cancel_timer(boost::asio::steady_timer& timer);
    void cancel_protocol_timeout();
    void arm_protocol_timeout(std::chrono::milliseconds timeout, std::string_view phase, SessionEnd reason = SessionEnd::Disconnected);
    void update_protocol_timeout();
    void set_protocol_state(ProtocolState state);
    void schedule_inactivity_timeout();

    void read_from_source(PacketDirection direction);
    void handle_read(PacketDirection direction, const boost::system::error_code& error, std::size_t received_byte_count);
    void process_client_data(std::span<const std::byte> received_data);
    void process_server_data(std::span<const std::byte> received_data);
    std::optional<std::vector<std::byte>> process_client_encryption_boundary(std::span<const std::byte> received_data);
    void forward(PacketDirection direction, std::vector<std::byte> data);

    std::expected<void, std::string> queue_packet_write(PlayPacketEvent event, std::vector<std::byte> data);
    bool queue_write(PacketDirection direction, std::vector<std::byte> data, PacketWriteCompletion completion);
    void start_write(PacketDirection direction);
    void handle_write_completion(PacketDirection direction, const std::shared_ptr<PendingPacketWrite>& write, const boost::system::error_code& error, std::size_t count);
    void release_delayed_writes(PacketDirection direction);
    void clear_network_delay();
    void refresh_network_delay();
    void monitor_network_delay();

    void process_initial_client_handshake_data(std::span<const std::byte> received_data);
    void inspect_received_data(std::span<const std::byte> received_data, PacketDirection direction);
    void inspect_frame(const MinecraftFrame& frame, PacketDirection direction);
    void inspect_handshake_frame(const MinecraftFrame& frame);
    void inspect_status_frame(const MinecraftFrame& frame, PacketDirection direction);
    void inspect_configuration_frame(const MinecraftFrame& frame, PacketDirection direction);
    void inspect_play_frame(const MinecraftFrame& frame, PacketDirection direction);
    bool inspect_play_state_change(const MinecraftPacket& packet, const PacketContext& context);
    void disable_frame_inspection();
    void handle_inspection_failure();
    std::optional<std::vector<std::byte>> process_intercepted_data(std::span<const std::byte> plaintext_data, PacketDirection direction);
    std::optional<std::vector<std::byte>> process_agent_encrypted_data(std::span<const std::byte> encrypted_data, PacketDirection direction);

    void inspect_login_frame(const MinecraftFrame& frame, PacketDirection direction);
    void inspect_client_login_frame(const MinecraftFrame& frame);
    void inspect_login_start(const MinecraftFrame& frame);
    void inspect_encryption_response(const MinecraftFrame& frame);
    void enable_agent_encryption(const EncryptionResponsePacket& response);
    void inspect_login_acknowledged(const MinecraftFrame& frame);
    void inspect_server_login_frame(const MinecraftFrame& frame);
    void inspect_encryption_request(const MinecraftFrame& frame);
    void inspect_set_compression(const MinecraftFrame& frame);

    void observe_fingerprint(const MinecraftFrame& frame);
    void publish_event(PlayPacketEvent event);

    bool process_play_frame(const MinecraftFrame& wire_frame, const MinecraftFrame& packet_frame, const PacketContext& context, std::vector<std::byte>& output);
    void stage_manual_interception(PlayPacketEvent event, const MinecraftPacket& outgoing, std::vector<std::byte> frame, std::vector<std::byte>& output);
    bool interception_context_matches(const PacketContext& context) const;
    std::string release_interception(std::uint64_t sequence, InterceptionRelease action);
    void expire_interception();
    void cancel_interception_timeout();
    void schedule_interception_timeout();

    bool script_replacement_active() const;
    std::expected<std::uint64_t, std::string> add_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction, std::uint64_t timeout_ms, std::string name, ReplacementCompletion completion, ExecutionPermission permission, bool managed);
    void stage_script_replacement(PlayPacketEvent event, const MinecraftPacket& outgoing, std::vector<std::byte> frame, std::vector<std::byte>& output);
    void schedule_script_replacement_timeout();
    void expire_script_replacement(PacketReplacement::Clock::time_point now = PacketReplacement::Clock::now());
    std::vector<ReplacementCompletion> cancel_script_replacements(const std::string& reason);

    std::function<void()> closed_callback;

    std::vector<ScriptReplacement> script_replacements;
    std::uint64_t next_replacement = 0;

    std::shared_ptr<PacketObserver> packet_observer;
    std::shared_ptr<FingerprintCollector> fingerprint_collector;
    std::uint64_t fingerprint_session = 0;

    MinecraftInterface minecraft;
    std::map<std::uint64_t, bool> pending_interface_cleanup;
    void flush_interface_cleanup();
    void correct_menu(const std::vector<MinecraftPacket>& packets);
    bool observe_interface(const PacketContext& context, std::int32_t identifier, std::span<const std::byte> payload, std::vector<std::byte>& output);
    void observe_released_frames(std::vector<std::byte>& frames, const PacketContext& context);

    PacketInterception interception;
    std::optional<PlayPacketInterception> last_interception_decision;
    std::optional<PlayPacketDelivery> last_interception_write;
    std::optional<PacketHistory> packet_history;
    std::optional<EntityTracker> entity_tracker;
    PacketDraftStore packet_drafts;
    PacketVariationWorkspace variation_workspace;
    std::deque<DraftSendStatus> draft_sends;

    Endpoint client_endpoint;
    Endpoint server_endpoint;

    std::optional<std::uint64_t> interception_generation;
    std::optional<std::int32_t> interception_compression;

    boost::asio::steady_timer interception_timer;
    boost::asio::steady_timer protocol_timer;
    boost::asio::steady_timer inactivity_timer;
    boost::asio::steady_timer delay_rule_timer;
    bool delay_monitor_pending = false;
    std::string delay_error;

    ProxyTimeouts timeouts;
    std::uint64_t protocol_timeout_generation = 0;
    std::chrono::steady_clock::time_point last_activity;
    std::chrono::steady_clock::time_point client_received_at{};
    std::chrono::steady_clock::time_point server_received_at{};

    UpstreamTarget upstream_target;
    std::string client_address;
    std::array<std::byte, RELAY_BUFFER_SIZE> client_receive_buffer{};
    std::array<std::byte, RELAY_BUFFER_SIZE> server_receive_buffer{};

    MinecraftFrameDecoder client_frame_decoder;
    MinecraftFrameDecoder server_frame_decoder;

    ProxyMode proxy_mode;
    ProtocolState protocol_state = ProtocolState::Handshake;
    std::uint64_t protocol_generation = 0;
    std::optional<std::int32_t> client_protocol_version;
    std::optional<std::int32_t> compression_threshold;
    bool set_compression_received = false;
    bool encryption_request_received = false;
    bool login_success_received = false;
    bool finish_configuration_received = false;
    bool configuration_restart_requested = false;
    bool client_frame_inspection_enabled = true;
    bool server_frame_inspection_enabled = true;

    bool connection_closed = false;
    SessionEnd session_end = SessionEnd::None;
    bool connection_closing = false;
    bool connection_started = false;
    std::vector<std::byte> initial_client_data_buffer;

    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher;
    PlayPacketEventSource play_event_source;
    std::uint64_t last_observation_sequence = 0;

    std::shared_ptr<AgentKeyStore> agent_key_store;
    std::optional<AesCfb8Cipher> agent_client_decryptor;
    std::optional<AesCfb8Cipher> agent_server_decryptor;
    bool agent_encryption_enabled = false;
    bool wire_encryption_started = false;
};

}
