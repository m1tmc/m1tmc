#include "transport/ProxySession.hpp"
#include "control/EntityInspection.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/MinecraftCompression.hpp"
#include "interception/StatusPacketInterceptor.hpp"
#include "protocol/login/LoginPacketEncoder.hpp"
#include "session/UpstreamLoginEncryption.hpp"
#include "auth/MinecraftSessionJoin.hpp"
#include "crypto/AesCfb8Cipher.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyPolicy.hpp"
#include "codec/VarInt.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketObserver.hpp"
#include "protocol/play/PlayPacketTransformer.hpp"
#include "protocol/play/PlayPacketTransformApplier.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>

#include <iostream>
#include <span>
#include <syncstream>
#include <utility>
#include <string_view>
#include <memory>
#include <optional>
#include <vector>

namespace m1tmc {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::move;
using std::osyncstream;
using std::size_t;
using std::span;
using std::string_view;
using std::to_string;
using std::make_shared;
using std::nullopt;
using std::optional;
using std::vector;
using std::int32_t;

namespace {

constexpr string_view STATUS_DESCRIPTION_OVERRIDE = "Intercepted by m1tmc";
constexpr int32_t LOGIN_ENCRYPTION_PACKET_IDENTIFIER = 0x01;
constexpr int32_t LOGIN_SUCCESS_PACKET_IDENTIFIER = 0x02;
constexpr int32_t LOGIN_ACKNOWLEDGED_PACKET_IDENTIFIER = 0x03;
constexpr int32_t SET_COMPRESSION_PACKET_IDENTIFIER = 0x03;
constexpr int32_t FINISH_CONFIGURATION_PACKET_IDENTIFIER = 0x03;

string_view get_handshake_intent_name(HandshakeIntent intent) {
    if (intent == HandshakeIntent::Status) {
        return "Status";
    }

    if (intent == HandshakeIntent::Login) {
        return "Login";
    }

    return "Transfer";
}

string_view get_packet_direction_name(PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return "Client -> server";
    }

    return "Server -> client";
}

}

ProxySession::ProxySession(
    tcp::socket client_socket,
    io_context& input_output_context,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketEventDispatcher> play_event_dispatcher,
    std::shared_ptr<AgentKeyStore> agent_key_store
) : client_socket(move(client_socket)),
      server_socket(input_output_context),
      interception_timer(input_output_context),
      upstream_target(move(upstream_target)),
      proxy_mode(proxy_mode),
      play_packet_transform_config(move(play_packet_transform_config)),
      minecraft_session(move(minecraft_session)),
      play_event_dispatcher(move(play_event_dispatcher)),
      agent_key_store(move(agent_key_store)) {}

void ProxySession::connect_to_server() {
    auto current_session = shared_from_this();

    server_socket.async_connect(upstream_target.endpoint, [current_session](const error_code& error) {
        if (error) {
            osyncstream(cout) << "Server connection failed: " << error.message() << '\n';
            current_session->close_connection();
            return;
        }

        osyncstream(cout) << "Server connection established.\n";
        current_session->start_relay();
    });
}

void ProxySession::start_relay() {
    read_from_client();
    read_from_server();
}

void ProxySession::read_from_client() {
    if (connection_closed) {
        return;
    }
    auto current_session = shared_from_this();

    client_socket.async_read_some(buffer(client_receive_buffer), [current_session](const error_code& error, size_t received_byte_count) {
        current_session->handle_client_read(error, received_byte_count);
    });
}

void ProxySession::read_from_server() {
    if (connection_closed) {
        return;
    }
    auto current_session = shared_from_this();

    server_socket.async_read_some(buffer(server_receive_buffer), [current_session](const error_code& error, size_t received_byte_count) {
        current_session->handle_server_read(error, received_byte_count);
    });
}

void ProxySession::handle_client_read(const error_code& error, size_t received_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    const span<const std::byte> received_data(client_receive_buffer.data(), received_byte_count);
    if (protocol_state == ProtocolState::Handshake) {
        process_initial_client_handshake_data(received_data);
        return;
    }

    if (proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled) {
        auto transformed_data = process_agent_client_encrypted_data(received_data);

        if (!transformed_data) {
            return;
        }

        if (transformed_data->empty()) {
            read_from_client();
            return;
        }

        forward_transformed_client_data_to_server(move(*transformed_data));
        return;
    }

    const bool agent_encryption_was_enabled = agent_encryption_enabled;
    inspect_client_data(received_data);

    if (connection_closed) {
        return;
    }

    if (proxy_mode == ProxyMode::AgentIntercept && !agent_encryption_was_enabled && agent_encryption_enabled) {
        auto encrypted_trailing_data = client_frame_decoder.take_buffered_data();

        if (!encrypted_trailing_data.empty()) {
            if (encrypted_trailing_data.size() > received_data.size()) {
                osyncstream(cout) << "Agent encryption boundary is inconsistent.\n";
                close_connection();
                return;
            }

            osyncstream(cout) << "Agent encryption boundary contained " << encrypted_trailing_data.size() << " trailing encrypted bytes.\n";

            auto reencrypted_trailing_data = process_agent_client_encrypted_data(encrypted_trailing_data);

            if (!reencrypted_trailing_data) {
                return;
            }

            const auto plaintext_prefix = received_data.first(received_data.size() - encrypted_trailing_data.size());

            vector<std::byte> transformed_data;
            transformed_data.reserve(plaintext_prefix.size() + reencrypted_trailing_data->size());
            transformed_data.insert(transformed_data.end(), plaintext_prefix.begin(), plaintext_prefix.end());
            transformed_data.insert(transformed_data.end(), reencrypted_trailing_data->begin(), reencrypted_trailing_data->end());
            forward_transformed_client_data_to_server(move(transformed_data));

            return;
        }
    }

    if (upstream_encryption_enabled) {
        if (!upstream_encryptor) {
            osyncstream(cout) << "Upstream encryption is enabled without an encryptor.\n";
            close_connection();
            return;
        }

        auto encrypted_data = upstream_encryptor->process(received_data);

        if (!encrypted_data) {
            osyncstream(cout) << "Client -> server encryption failed.\n";
            close_connection();
            return;
        }

        forward_encrypted_client_data_to_server(
            move(*encrypted_data)
        );
        return;
    }

    forward_transformed_client_data_to_server(vector<std::byte>(client_receive_buffer.begin(), client_receive_buffer.begin() + received_byte_count));
}

void ProxySession::process_initial_client_handshake_data(span<const std::byte> received_data) {
    initial_client_data_buffer.insert(initial_client_data_buffer.end(), received_data.begin(), received_data.end());

    const auto packet_length_result = decode_varint(initial_client_data_buffer);

    if (!packet_length_result) {
        osyncstream(cout) << "Initial Minecraft Handshake has a malformed packet length.\n";
        close_connection();
        return;
    }

    if (!packet_length_result->has_value()) {
        read_from_client();
        return;
    }

    const auto packet_length = **packet_length_result;
    if (packet_length.value <= 0 || static_cast<size_t>(packet_length.value) > MAXIMUM_INITIAL_HANDSHAKE_PACKET_SIZE) {
        osyncstream(cout) << "Initial Minecraft Handshake packet length is invalid.\n";
        close_connection();
        return;
    }

    const size_t packet_data_size = static_cast<size_t>(packet_length.value);
    const size_t complete_frame_size = packet_length.encoded_byte_count + packet_data_size;
    if (initial_client_data_buffer.size() < complete_frame_size) {
        read_from_client();
        return;
    }

    const span<const std::byte> packet_data(initial_client_data_buffer.data() + packet_length.encoded_byte_count, packet_data_size);
    const auto handshake_result = decode_handshake_packet(packet_data);
    if (!handshake_result) {
        osyncstream(cout) << "Initial Minecraft Handshake could not be decoded.\n";
        close_connection();
        return;
    }

    MinecraftFrame handshake_frame{vector<std::byte>(packet_data.begin(), packet_data.end())};

    osyncstream(cout) << "Client -> server Minecraft frame: length=" << handshake_frame.packet_data.size() << " bytes.\n";
    inspect_handshake_frame(handshake_frame);
    if (connection_closed) {
        return;
    }

    HandshakePacket rewritten_handshake = *handshake_result;
    rewritten_handshake.server_address = upstream_target.host;
    rewritten_handshake.server_port = upstream_target.port;

    const auto rewritten_packet = encode_handshake_packet(rewritten_handshake);
    if (!rewritten_packet) {
        osyncstream(cout) << "Rewritten Minecraft Handshake could not be encoded.\n";
        close_connection();
        return;
    }

    const auto rewritten_frame = encode_minecraft_frame(*rewritten_packet);
    if (!rewritten_frame) {
        osyncstream(cout) << "Rewritten Minecraft Handshake frame could not be encoded.\n";
        close_connection();
        return;
    }

    vector<std::byte> transformed_data = *rewritten_frame;

    const size_t trailing_byte_count = initial_client_data_buffer.size() - complete_frame_size;

    if (trailing_byte_count != 0) {
        const span<const std::byte> trailing_data(initial_client_data_buffer.data() + complete_frame_size, trailing_byte_count);

        inspect_client_data(trailing_data);
        if (connection_closed) {
            return;
        }

        transformed_data.insert(transformed_data.end(), trailing_data.begin(), trailing_data.end());
    }

    osyncstream(cout)
        << "Rewritten upstream Handshake:\n"
        << "  Server address: " << rewritten_handshake.server_address << '\n'
        << "  Server port:    " << rewritten_handshake.server_port << '\n';

    initial_client_data_buffer.clear();
    forward_transformed_client_data_to_server(move(transformed_data));
}

void ProxySession::handle_server_read(const error_code& error, size_t received_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    const span<const std::byte> received_data(server_receive_buffer.data(), received_byte_count);

    if (proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled) {
        auto transformed_data = process_agent_server_encrypted_data(received_data);

        if (!transformed_data) {
            return;
        }

        if (transformed_data->empty()) {
            read_from_server();
            return;
        }

        forward_transformed_server_data_to_client(move(*transformed_data));

        return;
    }

    if (proxy_mode == ProxyMode::Relay || proxy_mode == ProxyMode::AgentIntercept) {
        inspect_server_data(received_data);
        forward_server_receive_buffer_to_client(received_byte_count);
        return;
    }

    if (protocol_state == ProtocolState::Status) {
        process_server_status_data(received_data);
        return;
    }

    if (upstream_encryption_enabled) {
        if (!upstream_decryptor) {
            osyncstream(cout) << "Upstream encryption is enabled without a decryptor.\n";
            close_connection();
            return;
        }

        auto decrypted_data = upstream_decryptor->process(received_data);

        if (!decrypted_data) {
            osyncstream(cout) << "Server -> client decryption failed.\n";
            close_connection();
            return;
        }

        if (protocol_state == ProtocolState::Login) {
            process_server_login_data(*decrypted_data);
            return;
        }

        if (protocol_state == ProtocolState::Configuration) {
            process_server_configuration_data(*decrypted_data);
            return;
        }

        inspect_server_data(*decrypted_data);

        if (connection_closed) {
            return;
        }

        forward_transformed_server_data_to_client(move(*decrypted_data));
        return;
    }

    if (protocol_state == ProtocolState::Login) {
        process_server_login_data(received_data);
        return;
    }

    if (protocol_state == ProtocolState::Configuration) {
        process_server_configuration_data(received_data);
        return;
    }

    inspect_server_data(received_data);
    forward_server_receive_buffer_to_client(received_byte_count);
}

void ProxySession::handle_server_write(const error_code& error, size_t transferred_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    client_to_server_byte_count += transferred_byte_count;
    read_from_client();
}

void ProxySession::handle_client_write(const error_code& error, size_t transferred_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    server_to_client_byte_count += transferred_byte_count;
    read_from_server();
}

void ProxySession::disable_frame_inspection() {
    client_frame_inspection_enabled = false;
    server_frame_inspection_enabled = false;
    osyncstream(cout) << "Minecraft packet inspection stopped; traffic will continue to be relayed without inspection.\n";
}

void ProxySession::inspect_client_data(span<const std::byte> received_data) {
    if (!client_frame_inspection_enabled) {
        return;
    }
    const bool agent_encryption_was_enabled = agent_encryption_enabled;

    client_frame_decoder.append(received_data);

    while (client_frame_inspection_enabled) {
        const auto decoded_frame = client_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Client -> server Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return;
        }

        if (!decoded_frame->has_value()) {
            return;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;

        if (protocol_state != ProtocolState::Play) {
            osyncstream(cout) << "Client -> server Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";
        }

        if (!compression_threshold) {
            inspect_client_frame(wire_frame);

            if (connection_closed || !client_frame_inspection_enabled || (!agent_encryption_was_enabled && agent_encryption_enabled)) {
                return;
            }

            continue;
        }

        const auto packet_data = decode_compressed_packet(wire_frame.packet_data, *compression_threshold);
        if (!packet_data) {
            osyncstream(cout) << "Client -> server compressed Minecraft packet could not be decoded.\n";
            handle_inspection_failure();
            return;
        }

        MinecraftFrame decoded_packet_frame{move(*packet_data)};
        inspect_client_frame(decoded_packet_frame);

        if (connection_closed || !client_frame_inspection_enabled || (!agent_encryption_was_enabled && agent_encryption_enabled)) {
            return;
        }
    }
}

void ProxySession::inspect_server_data(span<const std::byte> received_data) {
    if (!server_frame_inspection_enabled) {
        return;
    }

    server_frame_decoder.append(received_data);

    while (server_frame_inspection_enabled) {
        const auto decoded_frame = server_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Server -> client Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return;
        }

        if (!decoded_frame->has_value()) {
            return;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;

        if (protocol_state != ProtocolState::Play) {
            osyncstream(cout)
                << "Server -> client Minecraft frame: length="
                << wire_frame.packet_data.size()
                << " bytes.\n";
        }

        if (!compression_threshold) {
            inspect_server_frame(wire_frame);

            if (connection_closed || !server_frame_inspection_enabled) {
                return;
            }

            continue;
        }

        auto packet_data =
            decode_compressed_packet(wire_frame.packet_data, *compression_threshold);

        if (!packet_data) {
            osyncstream(cout)
                << "Server -> client compressed Minecraft packet could not be decoded.\n";
            handle_inspection_failure();
            return;
        }

        MinecraftFrame decoded_packet_frame{move(*packet_data)};
        inspect_server_frame(decoded_packet_frame);

        if (connection_closed || !server_frame_inspection_enabled) {
            return;
        }
    }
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
    if (fingerprint_collector) fingerprint_collector->close_session(fingerprint_session);
    script_replacement.cancel();
    if (replacement_completion) {
        auto completion = std::move(replacement_completion);
        completion(std::unexpected("Session closed before replacement."));
    }
    cancel_interception_timeout();
    if (interception.head()) {
        const auto& head = *interception.head();
        publish_event(play_event_source.make_interception_event(head.context, head.packet.identifier, head.sequence, "session_closed", interception.queued_frames(), interception.queued_bytes()));
    }
    interception.clear();
    client_writes.cancel(boost::asio::error::operation_aborted);
    server_writes.cancel(boost::asio::error::operation_aborted);

    error_code ignored_error;
    client_socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    client_socket.close(ignored_error);
    server_socket.shutdown(tcp::socket::shutdown_both, ignored_error);
    server_socket.close(ignored_error);

    osyncstream(cout) << "Session closed. Client -> server: " << client_to_server_byte_count << " bytes, server -> client: " << server_to_client_byte_count << " bytes.\n";
}

void ProxySession::inspect_client_frame(const MinecraftFrame& frame) {
    if (protocol_state == ProtocolState::Handshake) {
        inspect_handshake_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Status) {
        inspect_client_status_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Login) {
        inspect_client_login_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Configuration) {
        inspect_client_configuration_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Play) {
        inspect_play_frame(frame, PacketDirection::ClientToServer);
    }
}

void ProxySession::inspect_handshake_frame(const MinecraftFrame& frame) {
    const auto handshake_result = decode_handshake_packet(frame.packet_data);

    if (!handshake_result) {
        osyncstream(cout) << "Handshake inspection failed because the packet was malformed or unsupported.\n";
        handle_inspection_failure();
        return;
    }

    const HandshakePacket& handshake_packet = *handshake_result;

    client_protocol_version = handshake_packet.protocol_version;

    if (!supports_protocol_for_mode(proxy_mode, handshake_packet.protocol_version)) {
        osyncstream(cout)
            << "Unsupported Minecraft protocol for interception: " << handshake_packet.protocol_version << '\n'
            << "  Supported protocol: " << MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 << '\n';

        close_connection();
        return;
    }

    if (handshake_packet.intent == HandshakeIntent::Status) {
        protocol_state = ProtocolState::Status;
    } else {
        protocol_state = ProtocolState::Login;
    }

    osyncstream(cout)
        << "Handshake:\n"
        << "  Protocol version: " << handshake_packet.protocol_version << '\n'
        << "  Server address:    " << handshake_packet.server_address << '\n'
        << "  Server port:       " << handshake_packet.server_port << '\n'
        << "  Intent:            " << get_handshake_intent_name(handshake_packet.intent) << '\n';

    if (proxy_mode == ProxyMode::Relay && !is_supported_interception_protocol(handshake_packet.protocol_version)) {
        client_frame_inspection_enabled = false;
        server_frame_inspection_enabled = false;

        osyncstream(cout)
            << "Relay mode: protocol " << handshake_packet.protocol_version
            << " is not supported for packet inspection; continuing as raw relay.\n";
    }
}

void ProxySession::inspect_client_status_frame(const MinecraftFrame& frame) {
    const auto packet_type_result = decode_status_packet_type(frame.packet_data);

    if (!packet_type_result) {
        osyncstream(cout) << "Client -> server Status packet could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_type_result == StatusPacketType::StatusInformation) {
        const auto status_request_result = decode_status_request_packet(frame.packet_data);

        if (!status_request_result) {
            osyncstream(cout) << "Client -> server Status Request was malformed.\n";
            handle_inspection_failure();
            return;
        }

        osyncstream(cout) << "Client -> server STATUS REQUEST\n";
        return;
    }

    const auto ping_result = decode_status_ping_packet(frame.packet_data);

    if (!ping_result) {
        osyncstream(cout) << "Client -> server Status Ping was malformed.\n";
        handle_inspection_failure();
        return;
    }

    osyncstream(cout)
        << "Client -> server STATUS PING\n"
        << "  Payload: " << ping_result->payload << '\n';
}

void ProxySession::forward_server_receive_buffer_to_client(size_t received_byte_count) {
    forward_transformed_server_data_to_client(vector<std::byte>(server_receive_buffer.begin(), server_receive_buffer.begin() + received_byte_count));
}

void ProxySession::forward_transformed_server_data_to_client(vector<std::byte> transformed_data) {
    queue_write(PacketDirection::ServerToClient, move(transformed_data), [this](const error_code& error, size_t count) { handle_client_write(error, count); });
}

void ProxySession::forward_transformed_client_data_to_server(vector<std::byte> transformed_data) {
    queue_write(PacketDirection::ClientToServer, move(transformed_data), [this](const error_code& error, size_t count) { handle_server_write(error, count); });
}

void ProxySession::queue_write(PacketDirection direction, vector<std::byte> data, std::function<void(const error_code&, size_t)> completion) {
    if (connection_closed) {
        return;
    }
    auto& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    if (!queue.push(make_shared<PendingPacketWrite>(PendingPacketWrite{move(data), move(completion)}))) {
        osyncstream(cout) << "Output queue is full; closing session.\n";
        close_connection();
        return;
    }
    start_write(direction);
}

void ProxySession::start_write(PacketDirection direction) {
    if (connection_closed) {
        return;
    }
    auto& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    auto write = queue.begin();
    if (!write) {
        return;
    }
    auto current_session = shared_from_this();
    auto& socket = direction == PacketDirection::ClientToServer ? server_socket : client_socket;
    async_write(socket, buffer(write->data), [current_session, direction, write](const error_code& error, size_t count) {
        if (current_session->connection_closed) {
            return;
        }
        auto& completed_queue = direction == PacketDirection::ClientToServer ? current_session->server_writes : current_session->client_writes;
        completed_queue.complete();
        write->completion(error, count);
        if (error) {
            current_session->close_connection();
            return;
        }
        current_session->start_write(direction);
    });
}

SessionSnapshot ProxySession::snapshot(std::uint64_t number) const {
    return {number, protocol_state, client_protocol_version, agent_encryption_enabled, can_inject(), compression_threshold, client_to_server_byte_count, server_to_client_byte_count, client_frame_inspection_enabled && server_frame_inspection_enabled};
}

PacketHistorySnapshot ProxySession::history_snapshot(const PacketHistoryFilter& filter) const {
    return packet_history ? packet_history->snapshot(filter) : PacketHistorySnapshot{};
}

EntitySnapshot ProxySession::entity_snapshot(std::string_view filter, bool include_removed) const {
    return entity_tracker ? entity_tracker->snapshot(filter, include_removed) : EntitySnapshot{};
}

EntityHistorySnapshot ProxySession::entity_history_snapshot(std::int32_t id, std::uint64_t generation) const {
    return entity_tracker ? entity_tracker->history(id, generation) : EntityHistorySnapshot{};
}

DraftWorkspaceSnapshot ProxySession::draft_snapshot() const {
    return {packet_drafts.snapshot(), draft_sends};
}

expected<PacketHistoryEntry, string> ProxySession::packet_snapshot(uint64_t sequence) const {
    if (connection_closed) return unexpected("Session is no longer active.");
    const auto packet = packet_history ? packet_history->find(sequence) : nullopt;
    if (!packet) return unexpected("Raw packet is no longer retained or was skipped. Entity timeline metadata remains available.");
    return *packet;
}

std::expected<std::uint64_t, std::string> ProxySession::create_draft(const PacketHistoryEntry& entry) {
    if (connection_closed || entry.context.protocol_version != client_protocol_version || entry.context.state != protocol_state) {
        return std::unexpected("Packet context no longer matches the active session.");
    }
    return packet_drafts.create(entry);
}

std::string ProxySession::draft_command(const DraftCommand& request) {
    if (connection_closed) return "Session is no longer active.";
    ConsoleCommand command{ConsoleAction::DraftEdit};
    command.draft_id = request.id;
    command.packet.payload = request.payload;
    command.expression = request.expression;
    switch (request.action) {
        case DraftAction::EditField: command.action = ConsoleAction::DraftEditField; break;
        case DraftAction::Edit: command.action = ConsoleAction::DraftEdit; break;
        case DraftAction::Reset: command.action = ConsoleAction::DraftReset; break;
        case DraftAction::Delete: command.action = ConsoleAction::DraftDelete; break;
        case DraftAction::Send: command.action = ConsoleAction::DraftSend; break;
    }
    return execute_draft_command(command);
}

void ProxySession::enable_history() {
    packet_history.emplace();
    entity_tracker.emplace();
}

void ProxySession::set_packet_observer(std::function<void(const PlayPacketEvent&)> observer) {
    packet_observer = std::move(observer);
}

void ProxySession::set_fingerprint_collector(std::shared_ptr<FingerprintCollector> collector, uint64_t session) {
    fingerprint_collector = move(collector);
    fingerprint_session = session;
}

void ProxySession::observe_fingerprint(const MinecraftFrame& frame) {
    if (!fingerprint_collector) return;
    FingerprintSource source;
    source.session = fingerprint_session;
    source.context = {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient};
    fingerprint_collector->record_frame(frame.packet_data, source);
}

void ProxySession::publish_event(PlayPacketEvent event) {
    if (fingerprint_collector) fingerprint_collector->record_play(event, fingerprint_session);
    if (entity_tracker) entity_tracker->record(event);
    if (packet_observer) packet_observer(event);
    if (event.delivery && event.delivery->held_sequence) last_interception_write = event.delivery;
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

std::string ProxySession::execute_packet_command(const ConsoleCommand& command) {
    switch (command.action) {
        case ConsoleAction::MutationGenerate:
        case ConsoleAction::MutationList:
        case ConsoleAction::MutationInspect:
        case ConsoleAction::MutationDraft:
        case ConsoleAction::MutationExport:
        case ConsoleAction::MutationScript:
            return execute_mutation_command(command);
        default:
            break;
    }
    if (command.action == ConsoleAction::Entities) return describe_entities(entity_snapshot(command.expression, command.include_removed_entities));
    if (command.action == ConsoleAction::EntityHistory) return describe_entity_history(entity_history_snapshot(command.entity_id, command.entity_generation));
    switch (command.action) {
        case ConsoleAction::InterceptArm:
        case ConsoleAction::InterceptInspect:
        case ConsoleAction::InterceptForward:
        case ConsoleAction::InterceptDrop:
        case ConsoleAction::InterceptEdit:
        case ConsoleAction::InterceptEditField:
        case ConsoleAction::InterceptReset:
        case ConsoleAction::InterceptCompare:
        case ConsoleAction::InterceptOff:
            return execute_interception_command(command);
        default:
            break;
    }
    if (!packet_history) {
        return "History is disabled.";
    }
    switch (command.action) {
        case ConsoleAction::DraftCreate:
        case ConsoleAction::DraftList:
        case ConsoleAction::DraftInspect:
        case ConsoleAction::DraftEditField:
        case ConsoleAction::DraftEdit:
        case ConsoleAction::DraftSend:
        case ConsoleAction::DraftCompare:
        case ConsoleAction::DraftReset:
        case ConsoleAction::DraftDelete:
            return execute_draft_command(command);
        default:
            break;
    }
    if (command.action == ConsoleAction::History) {
        return packet_history->list(command);
    }
    if (command.action == ConsoleAction::Inspect) {
        return packet_history->inspect(command.sequence);
    }
    const auto entry = packet_history->find(command.sequence);
    if (!entry) {
        return "Packet is not retained in this session.";
    }
    if (entry->context.protocol_version != client_protocol_version || entry->context.state != protocol_state) {
        return "Packet context no longer matches the active session.";
    }
    return inject_packet(entry->packet, entry->context.direction, entry->sequence);
}

std::string ProxySession::execute_draft_command(const ConsoleCommand& command) {
    if (command.action == ConsoleAction::DraftCreate) {
        const auto source = packet_history->find(command.sequence);
        if (!source) {
            return "Packet is not retained in this session.";
        }
        const auto created = packet_drafts.create(*source);
        return created ? "Created draft " + to_string(*created) + " from sequence " + to_string(command.sequence) + "." : created.error();
    }
    if (command.action == ConsoleAction::DraftCompare) {
        return packet_drafts.compare(command.draft_id);
    }
    if (command.action == ConsoleAction::DraftReset) {
        const auto reset = packet_drafts.reset(command.draft_id);
        return reset ? "Draft restored to its original payload. Nothing sent." : reset.error();
    }
    if (command.action == ConsoleAction::DraftList) {
        return packet_drafts.list();
    }
    if (command.action == ConsoleAction::DraftInspect) {
        return packet_drafts.inspect(command.draft_id);
    }
    if (command.action == ConsoleAction::DraftEditField) {
        const auto edited = packet_drafts.edit_field(command.draft_id, command.expression);
        return edited ? "Field updated. Nothing sent." : edited.error();
    }
    if (command.action == ConsoleAction::DraftEdit) {
        const auto edited = packet_drafts.edit(command.draft_id, command.packet.payload);
        return edited ? "Draft updated. Nothing sent." : edited.error();
    }
    if (command.action == ConsoleAction::DraftDelete) {
        return packet_drafts.erase(command.draft_id) ? "Draft deleted." : "Draft does not exist in this session.";
    }
    const auto draft = packet_drafts.find(command.draft_id);
    if (!draft) {
        return "Draft does not exist in this session.";
    }
    if (draft->context.protocol_version != client_protocol_version || draft->context.state != protocol_state) {
        return "Draft context no longer matches the active session.";
    }
    return inject_packet(draft->packet, draft->context.direction, draft->source_sequence, draft->id);
}

bool ProxySession::is_closed() const {
    return connection_closed;
}

bool ProxySession::can_inject() const {
    return !connection_closed && proxy_mode == ProxyMode::AgentIntercept && agent_encryption_enabled && protocol_state == ProtocolState::Play && client_protocol_version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
}

std::string ProxySession::inject_packet(const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of, std::optional<std::uint64_t> draft_id) {
    const auto result = queue_injected_packet(packet, direction, replay_of, draft_id);
    return result ? "Send " + to_string(*result) + " queued. Minecraft acceptance is not confirmed." : result.error();
}

std::expected<std::uint64_t, std::string> ProxySession::queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, std::optional<std::uint64_t> replay_of, std::optional<std::uint64_t> draft_id) {
    if (!can_inject()) {
        return std::unexpected("Injection requires an active encrypted protocol-772 Play session.");
    }
    if (interception.blocks(direction)) return std::unexpected("Injection blocked while a packet is held in this direction; forward or drop it first.");
    const PacketContext context{*client_protocol_version, protocol_state, direction};
    auto frame = encode_injected_packet(packet, context, compression_threshold);
    if (!frame) {
        return std::unexpected(frame.error());
    }
    auto& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    if (!queue.can_push(frame->size())) {
        return std::unexpected("Injection rejected: output queue is full.");
    }
    auto& cipher = direction == PacketDirection::ClientToServer ? agent_server_encryptor : agent_client_encryptor;
    auto encrypted = cipher->process(*frame);
    if (!encrypted) {
        close_connection();
        return std::unexpected("Injection encryption failed; session closed.");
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

void ProxySession::process_server_status_data(span<const std::byte> received_data) {
    server_frame_decoder.append(received_data);

    vector<std::byte> transformed_data;

    while (true) {
        const auto decoded_frame = server_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Server -> client Status frame stream could not be decoded.\n";
            close_connection();
            return;
        }

        if (!decoded_frame->has_value()) {
            break;
        }

        const MinecraftFrame& frame = **decoded_frame;

        osyncstream(cout) << "Server -> client Minecraft frame: length=" << frame.packet_data.size() << " bytes.\n";

        auto transformed_packet_data = process_server_status_frame(frame);

        if (!transformed_packet_data) {
            close_connection();
            return;
        }

        const auto encoded_frame = encode_minecraft_frame(*transformed_packet_data);

        if (!encoded_frame) {
            osyncstream(cout) << "Server -> client Status frame could not be encoded.\n";
            close_connection();
            return;
        }

        transformed_data.insert(transformed_data.end(), encoded_frame->begin(), encoded_frame->end());
    }

    if (transformed_data.empty()) {
        read_from_server();
        return;
    }

    forward_transformed_server_data_to_client(move(transformed_data));
}

optional<vector<std::byte>> ProxySession::process_server_status_frame(const MinecraftFrame& frame) {
    observe_fingerprint(frame);
    const auto packet_type_result = decode_status_packet_type(frame.packet_data);

    if (!packet_type_result) {
        osyncstream(cout) << "Server -> client Status packet could not be decoded.\n";
        return nullopt;
    }

    if (*packet_type_result == StatusPacketType::Ping) {
        const auto pong_result = decode_status_ping_packet(frame.packet_data);

        if (!pong_result) {
            osyncstream(cout) << "Server -> client Status Pong was malformed.\n";
            return nullopt;
        }

        osyncstream(cout)
            << "Server -> client STATUS PONG\n"
            << "  Payload: " << pong_result->payload << '\n';

        return frame.packet_data;
    }

    const auto status_response_result = decode_status_response_packet(frame.packet_data);

    if (!status_response_result) {
        osyncstream(cout) << "Server -> client Status Response was malformed.\n";
        return nullopt;
    }

    osyncstream(cout)
        << "Server -> client STATUS RESPONSE\n"
        << "  Original JSON: " << status_response_result->response_json << '\n';

    const auto interception_result = intercept_server_status_packet(frame.packet_data, STATUS_DESCRIPTION_OVERRIDE);

    if (!interception_result) {
        osyncstream(cout) << "Server -> client Status Response interception failed.\n";
        return nullopt;
    }

    if (!interception_result->has_value()) {
        return frame.packet_data;
    }

    const auto modified_status_response = decode_status_response_packet(**interception_result);

    if (modified_status_response) {
        osyncstream(cout) << "  Modified JSON: " << modified_status_response->response_json << '\n';
    }

    return **interception_result;
}

void ProxySession::inspect_client_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Client -> server Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier == 0x00) {
        const auto login_start = decode_login_start_packet(frame.packet_data);

        if (!login_start) {
            osyncstream(cout) << "Client -> server Login Start was malformed.\n";
            handle_inspection_failure();
            return;
        }

        if (entity_tracker) entity_tracker->set_local_profile(login_start->username, login_start->player_uuid);

        if (proxy_mode == ProxyMode::OnlineIntercept) {
            if (!minecraft_session) {
                osyncstream(cout) << "Online interception has no authenticated Minecraft session.\n";
                close_connection();
                return;
            }

            if (login_start->username != minecraft_session->profile_name) {
                osyncstream(cout)
                    << "Local client profile does not match the authenticated m1tmc profile.\n"
                    << "  Client:        " << login_start->username << '\n'
                    << "  Authenticated: " << minecraft_session->profile_name << '\n';

                close_connection();
                return;
            }
        }
        
        osyncstream(cout)
            << "Client -> server LOGIN START\n"
            << "  Username: " << login_start->username << '\n'
            << "  UUID:     16 bytes\n";

        return;
    }

    if (*packet_identifier == LOGIN_ENCRYPTION_PACKET_IDENTIFIER) {
        if (proxy_mode == ProxyMode::Relay || proxy_mode == ProxyMode::AgentIntercept) {
            const auto encryption_response = decode_encryption_response_packet(frame.packet_data);

            if (!encryption_response) {
                osyncstream(cout) << "Client -> server Encryption Response was malformed.\n";
                handle_inspection_failure();
                return;
            }

            if (!relay_encryption_request_received) {
                osyncstream(cout) << "Client sent Encryption Response before the server requested encryption.\n";
                handle_inspection_failure();
                return;
            }

            osyncstream(cout)
                << "Client -> server ENCRYPTION RESPONSE\n"
                << "  Encrypted shared secret: "
                << encryption_response->encrypted_shared_secret.size()
                << " bytes\n"
                << "  Encrypted verify token:  "
                << encryption_response->encrypted_verify_token.size()
                << " bytes\n";

            if (proxy_mode == ProxyMode::Relay) {
                client_frame_inspection_enabled = false;
                server_frame_inspection_enabled = false;

                osyncstream(cout)
                    << "Relay mode: encryption begins after this packet; "
                    << "subsequent traffic will be relayed without packet inspection.\n";

                return;
            }

            if (!agent_key_store) {
                osyncstream(cout) << "Agent interception has no AES key store.\n";
                close_connection();
                return;
            }

            const auto fingerprint = fingerprint_agent_secret(encryption_response->encrypted_shared_secret);
            if (!fingerprint) {
                osyncstream(cout) << "Could not fingerprint the login's encrypted secret.\n";
                close_connection();
                return;
            }
            auto agent_key = agent_key_store->take(*fingerprint);

            if (!agent_key) {
                osyncstream(cout) << "No matching agent secret for this login. Check that the M1K2 Java agent is loaded and connected to this proxy.\n";
                close_connection();
                return;
            }

            auto client_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
            auto server_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);
            auto server_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
            auto client_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);

            if (!client_decryptor || !server_encryptor || !server_decryptor || !client_encryptor) {
                osyncstream(cout) << "Agent AES-128-CFB8 cipher initialization failed.\n";
                close_connection();
                return;
            }

            agent_client_decryptor.emplace(move(*client_decryptor));
            agent_server_encryptor.emplace(move(*server_encryptor));
            agent_server_decryptor.emplace(move(*server_decryptor));
            agent_client_encryptor.emplace(move(*client_encryptor));

            agent_encryption_enabled = true;
            osyncstream(cout) << "Agent AES-128-CFB8 transparent re-encryption enabled for JVM PID " << agent_key->process_identifier << ".\n";
            return;
        }

        osyncstream(cout) << "Unexpected Encryption Response from local client while interception is enabled.\n";
        close_connection();
        return;
    }

    if (*packet_identifier == LOGIN_ACKNOWLEDGED_PACKET_IDENTIFIER) {
        if (!login_success_received) {
            osyncstream(cout) << "Client sent Login Acknowledged before Login Success.\n";
            handle_inspection_failure();
            return;
        }

        if (frame.packet_data.size() != 1) {
            osyncstream(cout) << "Client -> server Login Acknowledged was malformed.\n";
            handle_inspection_failure();
            return;
        }
        protocol_state = ProtocolState::Configuration;
        osyncstream(cout) << "Client -> server LOGIN ACKNOWLEDGED\n" << "Protocol state: Login -> Configuration\n";
        return;
    }

    osyncstream(cout) << "Client -> server Login packet: id=" << *packet_identifier << '\n';
}

void ProxySession::inspect_client_configuration_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_configuration_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Client -> server Configuration packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier != FINISH_CONFIGURATION_PACKET_IDENTIFIER) {
        return;
    }

    const auto finish_configuration = decode_finish_configuration_packet(frame.packet_data);

    if (!finish_configuration) {
        osyncstream(cout) << "Client -> server Finish Configuration was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (!finish_configuration_received) {
        osyncstream(cout) << "Client sent Finish Configuration before the server requested it.\n";
        handle_inspection_failure();
        return;
    }

    protocol_state = ProtocolState::Play;

    osyncstream(cout) << "Client -> server FINISH CONFIGURATION\n" << "Protocol state: Configuration -> Play\n";
}

void ProxySession::inspect_play_frame(const MinecraftFrame& frame, PacketDirection direction) {
    auto packet = decode_minecraft_packet(frame.packet_data);
    if (!packet) {
        osyncstream(cout) << get_packet_direction_name(direction) << " Play packet could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    auto event = play_event_source.make_event(move(*packet), PacketContext{client_protocol_version.value_or(-1), protocol_state, direction}, play_packet_transform_config, false);
    const bool failed = event.decode_error.has_value();
    publish_event(move(event));
    if (failed) {
        handle_inspection_failure();
    }
}

void ProxySession::forward_encrypted_client_data_to_server(vector<std::byte> encrypted_data) {
    forward_transformed_client_data_to_server(move(encrypted_data));
}

void ProxySession::process_server_login_data(span<const std::byte> received_data) {
    server_frame_decoder.append(received_data);

    vector<std::byte> forwarded_data;

    while (true) {
        const auto decoded_frame = server_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Server -> client Login frame stream could not be decoded.\n";
            close_connection();
            return;
        }

        if (!decoded_frame->has_value()) {
            break;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;
        vector<std::byte> decoded_packet_data;

        if (compression_threshold) {
            auto decompressed_packet = decode_compressed_packet(wire_frame.packet_data, *compression_threshold);

            if (!decompressed_packet) {
                osyncstream(cout) << "Server -> client compressed Login packet could not be decoded.\n";
                close_connection();
                return;
            }

            decoded_packet_data = move(*decompressed_packet);
        } else {
            decoded_packet_data = wire_frame.packet_data;
        }

        const MinecraftFrame decoded_packet_frame{move(decoded_packet_data)};
        const auto packet_identifier = decode_login_packet_identifier(decoded_packet_frame.packet_data);

        if (!packet_identifier) {
            osyncstream(cout) << "Server -> client Login packet identifier could not be decoded.\n";
            close_connection();
            return;
        }

        osyncstream(cout) << "Server -> client Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";

        if (*packet_identifier == LOGIN_ENCRYPTION_PACKET_IDENTIFIER) {
            if (proxy_mode == ProxyMode::OfflineIntercept) {
                osyncstream(cout) << "Offline interception cannot continue because the server requested online-mode encryption.\n";
                close_connection();
                return;
            }

            if (proxy_mode != ProxyMode::OnlineIntercept) {
                osyncstream(cout) << "Unexpected Login encryption handling state.\n";
                close_connection();
                return;
            }

            if (!forwarded_data.empty()) {
                osyncstream(cout) << "Encryption Request followed other unforwarded Login packets.\n";
                close_connection();
                return;
            }

            handle_server_encryption_request(decoded_packet_frame);
            return;
        }
        if (*packet_identifier == SET_COMPRESSION_PACKET_IDENTIFIER) {
            if (set_compression_received) {
                osyncstream(cout) << "Server sent Set Compression more than once.\n";
                close_connection();
                return;
            }

            const auto set_compression = decode_set_compression_packet(decoded_packet_frame.packet_data);
            if (!set_compression) {
                osyncstream(cout) << "Server -> client Set Compression was malformed.\n";
                close_connection();
                return;
            }
            set_compression_received = true;

            const auto encoded_frame = encode_minecraft_frame(wire_frame.packet_data);
            if (!encoded_frame) {
                osyncstream(cout) << "Server -> client Set Compression frame could not be encoded.\n";
                close_connection();
                return;
            }

            forwarded_data.insert(forwarded_data.end(), encoded_frame->begin(), encoded_frame->end());
            if (set_compression->threshold < 0) {
                compression_threshold.reset();
                osyncstream(cout) << "Server -> client SET COMPRESSION: disabled\n";
            } else {
                compression_threshold = set_compression->threshold;
                osyncstream(cout) << "Server -> client SET COMPRESSION\n  Threshold: " << *compression_threshold << " bytes\n";
            }
            continue;
        }

        if (*packet_identifier == LOGIN_SUCCESS_PACKET_IDENTIFIER) {
            login_success_received = true;
            osyncstream(cout) << "Server -> client LOGIN SUCCESS\n";
        }

        const auto encoded_frame = encode_minecraft_frame(wire_frame.packet_data);
        if (!encoded_frame) {
            osyncstream(cout) << "Server -> client Login frame could not be encoded.\n";
            close_connection();
            return;
        }

        forwarded_data.insert(forwarded_data.end(), encoded_frame->begin(), encoded_frame->end());
    }

    if (forwarded_data.empty()) {
        read_from_server();
        return;
    }

    forward_transformed_server_data_to_client(move(forwarded_data));
}

void ProxySession::process_server_configuration_data(span<const std::byte> received_data) {
    server_frame_decoder.append(received_data);

    vector<std::byte> forwarded_data;

    while (true) {
        const auto decoded_frame = server_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Server -> client Configuration frame stream could not be decoded.\n";
            close_connection();
            return;
        }

        if (!decoded_frame->has_value()) {
            break;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;

        vector<std::byte> decoded_packet_data;

        if (compression_threshold) {
            auto decompressed_packet = decode_compressed_packet(wire_frame.packet_data, *compression_threshold);

            if (!decompressed_packet) {
                osyncstream(cout) << "Server -> client compressed Configuration packet could not be decoded.\n";
                close_connection();
                return;
            }

            decoded_packet_data = move(*decompressed_packet);
        } else {
            decoded_packet_data = wire_frame.packet_data;
        }

        const MinecraftFrame decoded_packet_frame{move(decoded_packet_data)};
        observe_fingerprint(decoded_packet_frame);
        const auto packet_identifier = decode_configuration_packet_identifier(decoded_packet_frame.packet_data);

        if (!packet_identifier) {
            osyncstream(cout) << "Server -> client Configuration packet identifier could not be decoded.\n";
            close_connection();
            return;
        }

        osyncstream(cout) << "Server -> client Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";

        if (*packet_identifier == FINISH_CONFIGURATION_PACKET_IDENTIFIER) {
            const auto finish_configuration = decode_finish_configuration_packet(decoded_packet_frame.packet_data);

            if (!finish_configuration) {
                osyncstream(cout) << "Server -> client Finish Configuration was malformed.\n";
                close_connection();
                return;
            }

            if (finish_configuration_received) {
                osyncstream(cout) << "Server sent Finish Configuration more than once.\n";
                close_connection();
                return;
            }

            finish_configuration_received = true;

            osyncstream(cout) << "Server -> client FINISH CONFIGURATION\n";
        }

        const auto encoded_frame = encode_minecraft_frame(wire_frame.packet_data);

        if (!encoded_frame) {
            osyncstream(cout) << "Server -> client Configuration frame could not be encoded.\n";
            close_connection();
            return;
        }

        forwarded_data.insert(forwarded_data.end(), encoded_frame->begin(), encoded_frame->end());
    }

    if (forwarded_data.empty()) {
        read_from_server();
        return;
    }

    forward_transformed_server_data_to_client(move(forwarded_data));
}

void ProxySession::handle_server_encryption_request(const MinecraftFrame& frame) {
    const auto encryption_request = decode_encryption_request_packet(frame.packet_data);

    if (!encryption_request) {
        osyncstream(cout) << "Server -> client Encryption Request was malformed.\n";
        close_connection();
        return;
    }

    osyncstream(cout)
        << "Server -> client ENCRYPTION REQUEST\n"
        << "  Server ID:           \"" << encryption_request->server_identifier << "\"\n"
        << "  Public key:          " << encryption_request->public_key.size() << " bytes\n"
        << "  Verify token:        " << encryption_request->verify_token.size() << " bytes\n"
        << "  Should authenticate: " << (encryption_request->should_authenticate ? "yes" : "no") << '\n';

    auto upstream_encryption = prepare_upstream_login_encryption(*encryption_request);

    if (!upstream_encryption) {
        osyncstream(cout) << "Upstream Login encryption could not be prepared.\n";
        close_connection();
        return;
    }

    if (proxy_mode != ProxyMode::OnlineIntercept) {
        osyncstream(cout) << "Upstream encryption takeover requested outside online interception mode.\n";
        close_connection();
        return;
    }

    if (encryption_request->should_authenticate) {
        if (!minecraft_session) {
            osyncstream(cout) << "Online interception requires an authenticated Minecraft session.\n";
            close_connection();
            return;
        }

        const auto join_result = join_minecraft_session(*minecraft_session, upstream_encryption->server_hash);

        if (!join_result) {
            osyncstream(cout) << "Minecraft session authorization failed.\n";
            close_connection();
            return;
        }

        osyncstream(cout) << "Minecraft session authorization succeeded.\n";
    }

    const auto encoded_encryption_response = encode_encryption_response_packet(upstream_encryption->encryption_response);

    if (!encoded_encryption_response) {
        osyncstream(cout) << "Prepared upstream Encryption Response could not be encoded.\n";
        close_connection();
        return;
    }

    const auto encoded_frame = encode_minecraft_frame(*encoded_encryption_response);

    if (!encoded_frame) {
        osyncstream(cout) << "Prepared upstream Encryption Response frame could not be encoded.\n";
        close_connection();
        return;
    }

    auto encryptor = AesCfb8Cipher::create_encryptor(upstream_encryption->shared_secret);
    auto decryptor = AesCfb8Cipher::create_decryptor(upstream_encryption->shared_secret);

    if (!encryptor || !decryptor) {
        osyncstream(cout) << "Upstream AES-128-CFB8 initialization failed.\n";
        close_connection();
        return;
    }

    upstream_encryptor.emplace(move(*encryptor));
    upstream_decryptor.emplace(move(*decryptor));

    osyncstream(cout)
        << "Prepared authenticated upstream encryption:\n"
        << "  Server hash:             " << upstream_encryption->server_hash << '\n'
        << "  Encrypted shared secret: " << upstream_encryption->encryption_response.encrypted_shared_secret.size() << " bytes\n"
        << "  Encrypted verify token:  " << upstream_encryption->encryption_response.encrypted_verify_token.size() << " bytes\n"
        << "  Encryption Response:     " << encoded_encryption_response->size() << " packet bytes\n";

    send_upstream_encryption_response(*encoded_frame);
}

void ProxySession::send_upstream_encryption_response(vector<std::byte> encoded_frame) {
    queue_write(PacketDirection::ClientToServer, move(encoded_frame), [this](const error_code& write_error, size_t) {
        if (write_error) {
            close_connection();
            return;
        }

        upstream_encryption_enabled = true;

        osyncstream(cout)
            << "Upstream ENCRYPTION RESPONSE sent.\n"
            << "Upstream AES-128-CFB8 encryption enabled.\n";

        read_from_server();
    });
}

void ProxySession::handle_inspection_failure() {
    if (is_inspection_failure_fatal(proxy_mode)) {
        close_connection();
        return;
    }

    disable_frame_inspection();
}

void ProxySession::inspect_server_frame(const MinecraftFrame& frame) {
    if (protocol_state == ProtocolState::Status) {
        inspect_server_status_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Login) {
        inspect_server_login_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Configuration) {
        inspect_server_configuration_frame(frame);
        return;
    }

    if (protocol_state == ProtocolState::Play) {
        inspect_play_frame(frame, PacketDirection::ServerToClient);
    }
}

void ProxySession::inspect_server_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Server -> client Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier == LOGIN_ENCRYPTION_PACKET_IDENTIFIER) {
        const auto encryption_request = decode_encryption_request_packet(frame.packet_data);

        if (!encryption_request) {
            osyncstream(cout) << "Server -> client Encryption Request was malformed.\n";
            handle_inspection_failure();
            return;
        }

        if (relay_encryption_request_received) {
            osyncstream(cout) << "Server sent Encryption Request more than once.\n";
            handle_inspection_failure();
            return;
        }

        relay_encryption_request_received = true;

        osyncstream(cout)
            << "Server -> client ENCRYPTION REQUEST\n"
            << "  Server ID:           \"" << encryption_request->server_identifier << "\"\n"
            << "  Public key:          " << encryption_request->public_key.size() << " bytes\n"
            << "  Verify token:        " << encryption_request->verify_token.size() << " bytes\n"
            << "  Should authenticate: " << (encryption_request->should_authenticate ? "yes" : "no") << '\n';

        return;
    }

    if (*packet_identifier == SET_COMPRESSION_PACKET_IDENTIFIER) {
        if (set_compression_received) {
            osyncstream(cout) << "Server sent Set Compression more than once.\n";
            handle_inspection_failure();
            return;
        }
        const auto set_compression = decode_set_compression_packet(frame.packet_data);

        if (!set_compression) {
            osyncstream(cout) << "Server -> client Set Compression was malformed.\n";
            handle_inspection_failure();
            return;
        }
        set_compression_received = true;

        if (set_compression->threshold < 0) {
            compression_threshold.reset();
            osyncstream(cout) << "Server -> client SET COMPRESSION: disabled\n";
        } else {
            compression_threshold = set_compression->threshold;
            osyncstream(cout) << "Server -> client SET COMPRESSION\n  Threshold: " << *compression_threshold << " bytes\n";
        }

        return;
    }

    if (*packet_identifier == LOGIN_SUCCESS_PACKET_IDENTIFIER) {
        login_success_received = true;
        osyncstream(cout) << "Server -> client LOGIN SUCCESS\n";
    }
}

void ProxySession::inspect_server_configuration_frame(const MinecraftFrame& frame) {
    observe_fingerprint(frame);
    const auto packet_identifier = decode_configuration_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Server -> client Configuration packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier != FINISH_CONFIGURATION_PACKET_IDENTIFIER) {
        return;
    }

    const auto finish_configuration = decode_finish_configuration_packet(frame.packet_data);

    if (!finish_configuration) {
        osyncstream(cout) << "Server -> client Finish Configuration was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (finish_configuration_received) {
        osyncstream(cout) << "Server sent Finish Configuration more than once.\n";
        handle_inspection_failure();
        return;
    }

    finish_configuration_received = true;
    osyncstream(cout) << "Server -> client FINISH CONFIGURATION\n";
}

void ProxySession::inspect_server_status_frame(const MinecraftFrame& frame) {
    observe_fingerprint(frame);
    const auto packet_type_result = decode_status_packet_type(frame.packet_data);

    if (!packet_type_result) {
        osyncstream(cout) << "Server -> client Status packet could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (*packet_type_result == StatusPacketType::Ping) {
        const auto pong_result = decode_status_ping_packet(frame.packet_data);

        if (!pong_result) {
            osyncstream(cout) << "Server -> client Status Pong was malformed.\n";
            handle_inspection_failure();
            return;
        }

        osyncstream(cout)
            << "Server -> client STATUS PONG\n"
            << "  Payload: " << pong_result->payload << '\n';

        return;
    }

    const auto status_response_result = decode_status_response_packet(frame.packet_data);

    if (!status_response_result) {
        osyncstream(cout) << "Server -> client Status Response was malformed.\n";
        handle_inspection_failure();
        return;
    }

    osyncstream(cout)
        << "Server -> client STATUS RESPONSE\n"
        << "  JSON: " << status_response_result->response_json << '\n';
}

optional<vector<std::byte>> ProxySession::process_agent_client_plaintext_data(span<const std::byte> plaintext_data) {
    client_frame_decoder.append(plaintext_data);
    vector<std::byte> transformed_stream;

    while (true) {
        const auto decoded_frame = client_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Client -> server Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return nullopt;
        }

        if (!decoded_frame->has_value()) {
            break;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;
        const optional<int32_t> frame_compression_threshold = compression_threshold;
        const ProtocolState frame_protocol_state = protocol_state;
        if (frame_protocol_state != ProtocolState::Play && interception.blocks(PacketDirection::ClientToServer)) {
            close_connection();
            return nullopt;
        }
        vector<std::byte> decoded_packet_data;

        if (frame_compression_threshold) {
            auto decompressed_packet = decode_compressed_packet(wire_frame.packet_data, *frame_compression_threshold);

            if (!decompressed_packet) {
                osyncstream(cout) << "Client -> server compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();
                return nullopt;
            }

            decoded_packet_data = move(*decompressed_packet);
        } else {
            decoded_packet_data = wire_frame.packet_data;
        }

        if (frame_protocol_state != ProtocolState::Play) {
            osyncstream(cout) << "Client -> server Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";
        }

        MinecraftFrame decoded_packet_frame{move(decoded_packet_data)};
        if (frame_protocol_state != ProtocolState::Play) {
            inspect_client_frame(decoded_packet_frame);
        }

        if (connection_closed || !client_frame_inspection_enabled) {
            return nullopt;
        }

        vector<std::byte> transformed_wire_packet_data = wire_frame.packet_data;
        optional<PlayPacketEvent> processed_event;

        if (frame_protocol_state == ProtocolState::Play) {
            auto packet = decode_minecraft_packet(decoded_packet_frame.packet_data);

            if (!packet) {
                osyncstream(cout) << "Client -> server Play packet could not be decoded for transformation.\n";
                handle_inspection_failure();
                return nullopt;
            }

            auto event = play_event_source.make_event(move(*packet), PacketContext{client_protocol_version.value_or(-1), frame_protocol_state, PacketDirection::ClientToServer}, play_packet_transform_config, true);
            if (event.decode_error || event.transform_error) {
                publish_event(move(event));
                handle_inspection_failure();
                return nullopt;
            }

            auto applied_transform = apply_play_packet_transform(wire_frame.packet_data, *event.transform, frame_compression_threshold);
            if (!applied_transform) {
                event.apply_error = applied_transform.error();
                publish_event(move(event));
                close_connection();
                return nullopt;
            }

            if (!applied_transform->has_value()) {
                publish_event(move(event));
                continue;
            }
            processed_event.emplace(move(event));
            transformed_wire_packet_data = move(**applied_transform);
        }

        auto encoded_frame = encode_minecraft_frame(transformed_wire_packet_data);

        if (!encoded_frame) {
            osyncstream(cout) << "Client -> server transformed Minecraft frame could not be encoded.\n";
            close_connection();
            return nullopt;
        }

        if (processed_event) {
            stage_interception(move(*processed_event), move(*encoded_frame), transformed_stream);
        } else {
            transformed_stream.insert(transformed_stream.end(), encoded_frame->begin(), encoded_frame->end());
        }
    }

    return transformed_stream;
}

optional<vector<std::byte>> ProxySession::process_agent_client_encrypted_data(span<const std::byte> encrypted_data) {
    if (!agent_client_decryptor || !agent_server_encryptor) {
        osyncstream(cout) << "Agent client encryption path is missing a cipher.\n";
        close_connection();
        return nullopt;
    }

    auto decrypted_data = agent_client_decryptor->process(encrypted_data);

    if (!decrypted_data) {
        osyncstream(cout) << "Client -> server agent decryption failed.\n";
        close_connection();
        return nullopt;
    }

    auto transformed_plaintext = process_agent_client_plaintext_data(*decrypted_data);

    if (!transformed_plaintext) {
        return nullopt;
    }

    auto reencrypted_data = agent_server_encryptor->process(*transformed_plaintext);

    if (!reencrypted_data) {
        osyncstream(cout) << "Client -> server agent re-encryption failed.\n";
        close_connection();
        return nullopt;
    }

    return move(*reencrypted_data);
}

optional<vector<std::byte>> ProxySession::process_agent_server_plaintext_data(span<const std::byte> plaintext_data) {
    server_frame_decoder.append(plaintext_data);
    vector<std::byte> transformed_stream;

    while (true) {
        const auto decoded_frame = server_frame_decoder.next_frame();

        if (!decoded_frame) {
            osyncstream(cout) << "Server -> client Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return nullopt;
        }

        if (!decoded_frame->has_value()) {
            break;
        }

        const MinecraftFrame& wire_frame = **decoded_frame;
        const optional<int32_t> frame_compression_threshold = compression_threshold;

        const ProtocolState frame_protocol_state = protocol_state;
        if (frame_protocol_state != ProtocolState::Play && interception.blocks(PacketDirection::ServerToClient)) {
            close_connection();
            return nullopt;
        }
        vector<std::byte> decoded_packet_data;

        if (frame_compression_threshold) {
            auto decompressed_packet = decode_compressed_packet(wire_frame.packet_data, *frame_compression_threshold);

            if (!decompressed_packet) {
                osyncstream(cout) << "Server -> client compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();
                return nullopt;
            }

            decoded_packet_data = move(*decompressed_packet);
        } else {
            decoded_packet_data = wire_frame.packet_data;
        }

        if (frame_protocol_state != ProtocolState::Play) {
            osyncstream(cout) << "Server -> client Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";
        }

        MinecraftFrame decoded_packet_frame{
            decoded_packet_data
        };

        if (frame_protocol_state != ProtocolState::Play) {
            inspect_server_frame(decoded_packet_frame);
        }

        if (connection_closed || !server_frame_inspection_enabled) {
            return nullopt;
        }

        vector<std::byte> transformed_wire_packet_data = wire_frame.packet_data;
        optional<PlayPacketEvent> processed_event;

        if (frame_protocol_state == ProtocolState::Play) {
            auto packet = decode_minecraft_packet(decoded_packet_frame.packet_data);

            if (!packet) {
                osyncstream(cout) << "Server -> client Play packet could not be decoded for transformation.\n";
                handle_inspection_failure();
                return nullopt;
            }

            auto event = play_event_source.make_event(move(*packet), PacketContext{client_protocol_version.value_or(-1), frame_protocol_state, PacketDirection::ServerToClient}, play_packet_transform_config, true);
            if (event.decode_error || event.transform_error) {
                publish_event(move(event));
                handle_inspection_failure();
                return nullopt;
            }

            auto applied_transform = apply_play_packet_transform(wire_frame.packet_data, *event.transform, frame_compression_threshold);
            if (!applied_transform) {
                event.apply_error = applied_transform.error();
                publish_event(move(event));
                close_connection();
                return nullopt;
            }

            if (!applied_transform->has_value()) {
                publish_event(move(event));
                continue;
            }
            processed_event.emplace(move(event));
            transformed_wire_packet_data = move(**applied_transform);
        }

        auto encoded_frame = encode_minecraft_frame(transformed_wire_packet_data);

        if (!encoded_frame) {
            osyncstream(cout) << "Server -> client transformed Minecraft frame could not be encoded.\n";
            close_connection();
            return nullopt;
        }

        if (processed_event) {
            stage_interception(move(*processed_event), move(*encoded_frame), transformed_stream);
        } else {
            transformed_stream.insert(transformed_stream.end(), encoded_frame->begin(), encoded_frame->end());
        }
    }

    return transformed_stream;
}

optional<vector<std::byte>> ProxySession::process_agent_server_encrypted_data(span<const std::byte> encrypted_data) {
    if (!agent_server_decryptor || !agent_client_encryptor) {
        osyncstream(cout) << "Agent server encryption path is missing a cipher.\n";
        close_connection();
        return nullopt;
    }

    auto decrypted_data = agent_server_decryptor->process(encrypted_data);

    if (!decrypted_data) {
        osyncstream(cout) << "Server -> client agent decryption failed.\n";
        close_connection();
        return nullopt;
    }

    auto transformed_plaintext = process_agent_server_plaintext_data(*decrypted_data);

    if (!transformed_plaintext) {
        return nullopt;
    }

    auto reencrypted_data = agent_client_encryptor->process(*transformed_plaintext);

    if (!reencrypted_data) {
        osyncstream(cout) << "Server -> client agent re-encryption failed.\n";
        close_connection();
        return nullopt;
    }

    return move(*reencrypted_data);
}

}
