#pragma once

#include "control/PacketReplacement.hpp"

#include <functional>

#include <expected>

#include "codec/MinecraftFrameDecoder.hpp"
#include "protocol/ProtocolState.hpp"
#include "auth/MinecraftSession.hpp"
#include "crypto/AesCfb8Cipher.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/PacketWriteQueue.hpp"
#include "control/PacketHistory.hpp"
#include "research/EntityTracker.hpp"
#include "research/FingerprintCollector.hpp"
#include "control/PacketInterception.hpp"
#include "control/InterceptionWorkspace.hpp"
#include <boost/asio/steady_timer.hpp>
#include "control/SessionSnapshot.hpp"
#include "control/DraftWorkspace.hpp"
#include "control/PacketDraftStore.hpp"
#include "control/MutationWorkspace.hpp"
#include "transport/UpstreamTarget.hpp"
#include "protocol/PacketDirection.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "agent/AgentKeyStore.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <optional>
#include <vector>

namespace m1tmc {

class ProxySession : public std::enable_shared_from_this<ProxySession> {
public:
    ProxySession(
    boost::asio::ip::tcp::socket client_socket,
    boost::asio::io_context& input_output_context,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher,
    std::shared_ptr<AgentKeyStore> agent_key_store
);
    InterceptionSnapshot interception_snapshot();
    void connect_to_server();
    void stop();
    std::expected<PacketHistoryEntry, std::string> packet_snapshot(std::uint64_t sequence) const;
    bool is_closed() const;
    bool can_inject() const;
    SessionSnapshot snapshot(std::uint64_t number) const;
    PacketHistorySnapshot history_snapshot(const PacketHistoryFilter& filter) const;
    EntitySnapshot entity_snapshot(std::string_view filter = {}, bool include_removed = false) const;
    EntityHistorySnapshot entity_history_snapshot(std::int32_t id, std::uint64_t generation = 0) const;
    std::expected<std::uint64_t, std::string> queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of = std::nullopt, std::optional<std::uint64_t> draft_id = std::nullopt);
    std::string inject_packet(const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of = std::nullopt, std::optional<std::uint64_t> draft_id = std::nullopt);
    std::expected<void, std::string> arm_script_replacement(const MinecraftPacket& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion);
    void cancel_script_replacement();
    void enable_history();
    DraftWorkspaceSnapshot draft_snapshot() const;
    std::expected<std::uint64_t, std::string> create_draft(const PacketHistoryEntry& entry);
    std::string draft_command(const DraftCommand& command);
    std::expected<PacketMutationBatch, std::string> generate_mutations(std::uint64_t draft, const PacketMutationRecipe& recipe);
    std::expected<std::uint64_t, std::string> stage_mutation(std::string_view batch_id, std::size_t index);
    std::string execute_packet_command(const ConsoleCommand& command);

    void set_packet_observer(std::function<void(const PlayPacketEvent&)> observer);
    void set_fingerprint_collector(std::shared_ptr<FingerprintCollector> collector, std::uint64_t session);

private:
    PacketReplacement script_replacement;
    ReplacementCompletion replacement_completion;
    std::function<void(const PlayPacketEvent&)> packet_observer;
    std::shared_ptr<FingerprintCollector> fingerprint_collector;
    std::uint64_t fingerprint_session = 0;
    void observe_fingerprint(const MinecraftFrame& frame);
    static constexpr std::size_t RELAY_BUFFER_SIZE = 65'536;
    static constexpr std::size_t MAXIMUM_INITIAL_HANDSHAKE_PACKET_SIZE = 2 * 1024;
    
    void stage_interception(PlayPacketEvent event, std::vector<std::byte> frame, std::vector<std::byte>& output);
    void schedule_interception_timeout();
    void cancel_interception_timeout();
    std::string release_interception(std::uint64_t sequence, bool drop, std::string action);
    std::string execute_interception_command(const ConsoleCommand& command);
    PacketInterception interception;
    std::optional<PlayPacketInterception> last_interception_decision;
    std::optional<PlayPacketDelivery> last_interception_write;
    void start_relay();
    void publish_event(PlayPacketEvent event);
    std::optional<PacketHistory> packet_history;
    std::optional<EntityTracker> entity_tracker;
    PacketDraftStore packet_drafts;
    MutationWorkspace mutation_workspace;
    std::string execute_mutation_command(const ConsoleCommand& command);
    std::deque<DraftSendStatus> draft_sends;
    std::string execute_draft_command(const ConsoleCommand& command);
    void queue_write(PacketDirection direction, std::vector<std::byte> data, std::function<void(const boost::system::error_code&, std::size_t)> completion);
    void start_write(PacketDirection direction);
    void read_from_client();
    void read_from_server();
    void handle_client_read(const boost::system::error_code& error, std::size_t received_byte_count);
    void handle_server_read(const boost::system::error_code& error, std::size_t received_byte_count);
    void handle_server_write(const boost::system::error_code& error, std::size_t transferred_byte_count);
    void handle_client_write(const boost::system::error_code& error, std::size_t transferred_byte_count);
    void inspect_client_data(std::span<const std::byte> received_data);
    void inspect_server_data(std::span<const std::byte> received_data);
    void inspect_client_status_frame(const MinecraftFrame& frame);
    void close_connection();
    void disable_frame_inspection();
    void handle_inspection_failure();
    void inspect_client_frame(const MinecraftFrame& frame);
    void inspect_handshake_frame(const MinecraftFrame& frame);
    void process_server_status_data(std::span<const std::byte> received_data);
    void forward_server_receive_buffer_to_client(std::size_t received_byte_count);
    void forward_transformed_server_data_to_client(std::vector<std::byte> transformed_data);
    void inspect_client_login_frame(const MinecraftFrame& frame);
    void process_server_login_data(std::span<const std::byte> received_data);
    void inspect_client_configuration_frame(const MinecraftFrame& frame);
    void process_server_configuration_data(std::span<const std::byte> received_data);
    void handle_server_encryption_request(const MinecraftFrame& frame);
    void send_upstream_encryption_response(std::vector<std::byte> encoded_frame);
    void forward_encrypted_client_data_to_server(std::vector<std::byte> encrypted_data);
    void process_initial_client_handshake_data(std::span<const std::byte> received_data);
    void forward_transformed_client_data_to_server(std::vector<std::byte> transformed_data);
    void inspect_play_frame(const MinecraftFrame& frame, PacketDirection direction);
    void inspect_server_status_frame(const MinecraftFrame& frame);
    void inspect_server_frame(const MinecraftFrame& frame);
    void inspect_server_login_frame(const MinecraftFrame& frame);
    void inspect_server_configuration_frame(const MinecraftFrame& frame);
    std::optional<std::vector<std::byte>> process_agent_client_encrypted_data(std::span<const std::byte> encrypted_data);
    std::optional<std::vector<std::byte>> process_agent_client_plaintext_data(std::span<const std::byte> plaintext_data);
    std::optional<std::vector<std::byte>> process_agent_server_encrypted_data(std::span<const std::byte> encrypted_data);
    std::optional<std::vector<std::byte>> process_agent_server_plaintext_data(std::span<const std::byte> plaintext_data);
    std::optional<std::vector<std::byte>> process_server_status_frame(const MinecraftFrame& frame);

    boost::asio::ip::tcp::socket client_socket;
    boost::asio::ip::tcp::socket server_socket;
    boost::asio::steady_timer interception_timer;
    UpstreamTarget upstream_target;
    std::array<std::byte, RELAY_BUFFER_SIZE> client_receive_buffer{};
    std::array<std::byte, RELAY_BUFFER_SIZE> server_receive_buffer{};
    MinecraftFrameDecoder client_frame_decoder;
    MinecraftFrameDecoder server_frame_decoder;
    ProxyMode proxy_mode;
    PlayPacketTransformConfig play_packet_transform_config;
    ProtocolState protocol_state = ProtocolState::Handshake;
    std::optional<std::int32_t> client_protocol_version;
    std::optional<std::int32_t> compression_threshold;
    bool set_compression_received = false;
    bool relay_encryption_request_received = false;
    bool login_success_received = false;
    bool finish_configuration_received = false;
    std::uint64_t client_to_server_byte_count = 0;
    std::uint64_t server_to_client_byte_count = 0;
    bool client_frame_inspection_enabled = true;
    bool server_frame_inspection_enabled = true;
    bool connection_closed = false;
    PacketWriteQueue client_writes;
    PacketWriteQueue server_writes;
    std::shared_ptr<const MinecraftSession> minecraft_session;
    std::optional<AesCfb8Cipher> upstream_encryptor;
    std::optional<AesCfb8Cipher> upstream_decryptor;
    bool upstream_encryption_enabled = false;
    std::vector<std::byte> initial_client_data_buffer;
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher;
    PlayPacketEventSource play_event_source;
    std::shared_ptr<AgentKeyStore> agent_key_store;
    std::optional<AesCfb8Cipher> agent_client_decryptor;
    std::optional<AesCfb8Cipher> agent_server_encryptor;
    std::optional<AesCfb8Cipher> agent_server_decryptor;
    std::optional<AesCfb8Cipher> agent_client_encryptor;
    bool agent_encryption_enabled = false;
};

}
