// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "transport/ProxyPolicy.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::cout;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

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

void ProxySession::process_initial_client_handshake_data(span<const byte> received_data) {
    initial_client_data_buffer.insert(initial_client_data_buffer.end(), received_data.begin(), received_data.end());

    const auto packet_length_result = decode_varint(initial_client_data_buffer);

    if (!packet_length_result) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Initial Minecraft Handshake has a malformed packet length.\n";
        close_connection();
        return;
    }

    if (!packet_length_result->has_value()) {
        read_from_source(PacketDirection::ClientToServer);
        return;
    }

    const auto packet_length = **packet_length_result;

    if (packet_length.value <= 0 || static_cast<size_t>(packet_length.value) > MAXIMUM_INITIAL_HANDSHAKE_PACKET_SIZE) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Initial Minecraft Handshake packet length is invalid.\n";
        close_connection();
        return;
    }

    const size_t packet_data_size = static_cast<size_t>(packet_length.value);
    const size_t complete_frame_size = packet_length.encoded_byte_count + packet_data_size;

    if (initial_client_data_buffer.size() < complete_frame_size) {
        read_from_source(PacketDirection::ClientToServer);
        return;
    }

    const span<const byte> packet_data(initial_client_data_buffer.data() + packet_length.encoded_byte_count, packet_data_size);
    const auto handshake_result = decode_handshake_packet(packet_data);

    if (!handshake_result) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Initial Minecraft Handshake could not be decoded.\n";
        close_connection();
        return;
    }

    MinecraftFrame handshake_frame{vector<byte>(packet_data.begin(), packet_data.end())};

    inspect_handshake_frame(handshake_frame);

    if (connection_closed) {
        return;
    }

    HandshakePacket rewritten_handshake = *handshake_result;
    rewritten_handshake.server_address = upstream_target.host;
    rewritten_handshake.server_port = upstream_target.port;

    const auto rewritten_packet = encode_handshake_packet(rewritten_handshake);

    if (!rewritten_packet) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Rewritten Minecraft Handshake could not be encoded.\n";
        close_connection();
        return;
    }

    const auto rewritten_frame = encode_minecraft_frame(*rewritten_packet);

    if (!rewritten_frame) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Rewritten Minecraft Handshake frame could not be encoded.\n";
        close_connection();
        return;
    }

    vector<byte> transformed_data = *rewritten_frame;

    const size_t trailing_byte_count = initial_client_data_buffer.size() - complete_frame_size;

    if (trailing_byte_count != 0) {
        const span<const byte> trailing_data(initial_client_data_buffer.data() + complete_frame_size, trailing_byte_count);

        inspect_received_data(trailing_data, PacketDirection::ClientToServer);

        if (connection_closed) {
            return;
        }

        transformed_data.insert(transformed_data.end(), trailing_data.begin(), trailing_data.end());
    }

    SynchronizedOutput(cout) << "[INFO] [Protocol] Rewritten upstream Handshake:\n"
                      << "  Server address: " << rewritten_handshake.server_address << '\n'
                      << "  Server port:    " << rewritten_handshake.server_port << '\n';

    initial_client_data_buffer = vector<byte>{};
    forward(PacketDirection::ClientToServer, std::move(transformed_data));
}

void ProxySession::inspect_received_data(span<const byte> received_data, PacketDirection direction) {
    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& decoder = from_client ? client_frame_decoder : server_frame_decoder;
    const auto& inspection_enabled = from_client ? client_frame_inspection_enabled : server_frame_inspection_enabled;

    if (!inspection_enabled) {
        return;
    }

    const bool encryption_was_enabled = agent_encryption_enabled;
    const auto direction_name = get_packet_direction_name(direction);

    if (!decoder.append(received_data)) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " Minecraft frame buffer limit reached.\n";
        handle_inspection_failure();
        return;
    }

    while (inspection_enabled) {
        const auto decoded_frame = decoder.next_frame();

        if (!decoded_frame) {
            SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return;
        }

        if (!decoded_frame->has_value()) {
            return;
        }

        const auto& wire_frame = **decoded_frame;

        MinecraftFrame decompressed_frame;

        if (compression_threshold) {
            auto packet_data = decode_compressed_packet(wire_frame.packet_data, *compression_threshold);

            if (!packet_data) {
                SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();
                return;
            }

            decompressed_frame.packet_data = std::move(*packet_data);
        }

        const auto& packet_frame = compression_threshold ? decompressed_frame : wire_frame;
        inspect_frame(packet_frame, direction);

        if (connection_closed || !inspection_enabled) {
            return;
        }

        if (from_client && !encryption_was_enabled && agent_encryption_enabled) {
            return;
        }
    }
}

void ProxySession::inspect_frame(const MinecraftFrame& frame, PacketDirection direction) {
    const bool from_client = direction == PacketDirection::ClientToServer;

    switch (protocol_state) {
        case ProtocolState::Handshake:
            if (from_client) {
                inspect_handshake_frame(frame);
            } else if (auto packet = decode_minecraft_packet(frame.packet_data)) {
                publish_event(play_event_source.make_received_event(std::move(*packet), {client_protocol_version.value_or(-1), ProtocolState::Handshake, direction}));
            }

            return;
        case ProtocolState::Status:
            inspect_status_frame(frame, direction);
            return;
        case ProtocolState::Login:
            inspect_login_frame(frame, direction);
            return;
        case ProtocolState::Configuration:
            inspect_configuration_frame(frame, direction);
            return;
        case ProtocolState::Play:
            inspect_play_frame(frame, direction);
            return;
    }
}

void ProxySession::inspect_handshake_frame(const MinecraftFrame& frame) {
    const auto handshake_result = decode_handshake_packet(frame.packet_data);

    if (handshake_result) {
        client_protocol_version = handshake_result->protocol_version;
    }

    if (auto packet = decode_minecraft_packet(frame.packet_data)) {
        publish_event(play_event_source.make_received_event(std::move(*packet), {client_protocol_version.value_or(-1), ProtocolState::Handshake, PacketDirection::ClientToServer}));
    }

    if (!handshake_result) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Handshake inspection failed because the packet was malformed or unsupported.\n";
        handle_inspection_failure();
        return;
    }

    const HandshakePacket& handshake_packet = *handshake_result;

    if (!supports_protocol_for_mode(proxy_mode, handshake_packet.protocol_version)) {
        SynchronizedOutput(cout) << "[WARN] [Protocol] Unsupported Minecraft protocol for interception: " << handshake_packet.protocol_version << '\n'
                          << "  Use m1tmc protocol-coverage --list-protocols to list supported versions.\n";

        close_connection(SessionEnd::UnsupportedVersion);
        return;
    }

    if (handshake_packet.intent == HandshakeIntent::Status) {
        set_protocol_state(ProtocolState::Status);
    } else {
        set_protocol_state(ProtocolState::Login);
    }

    SynchronizedOutput(cout) << "[INFO] [Protocol] Handshake:\n"
                      << "  Protocol version: " << handshake_packet.protocol_version << '\n'
                      << "  Server address:    " << handshake_packet.server_address << '\n'
                      << "  Server port:       " << handshake_packet.server_port << '\n'
                      << "  Intent:            " << get_handshake_intent_name(handshake_packet.intent) << '\n';

    if (proxy_mode == ProxyMode::Relay && !is_supported_interception_protocol(handshake_packet.protocol_version)) {
        disable_frame_inspection();

        SynchronizedOutput(cout) << "[INFO] [Protocol] Relay mode: protocol " << handshake_packet.protocol_version
                          << " is not supported for packet inspection; continuing as raw relay.\n";
    }
}

void ProxySession::inspect_status_frame(const MinecraftFrame& frame, PacketDirection direction) {
    if (direction == PacketDirection::ServerToClient) {
        observe_fingerprint(frame);
    }

    auto packet = decode_minecraft_packet(frame.packet_data);

    if (!packet) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << get_packet_direction_name(direction) << " Status packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    auto event = play_event_source.make_received_event(std::move(*packet), {client_protocol_version.value_or(-1), ProtocolState::Status, direction});
    const bool invalid = event.decode_error.has_value() || !event.original.name;
    publish_event(std::move(event));

    if (invalid) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Status packet was malformed or unsupported.\n";
        handle_inspection_failure();
    }
}

void ProxySession::inspect_configuration_frame(const MinecraftFrame& frame, PacketDirection direction) {
    const PacketContext context{client_protocol_version.value_or(-1), ProtocolState::Configuration, direction};
    const bool from_server = direction == PacketDirection::ServerToClient;

    if (from_server) {
        observe_fingerprint(frame);
    }

    auto packet = decode_minecraft_packet(frame.packet_data);

    if (!packet) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Configuration packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (from_server && context.protocol_version >= 775) {
        const auto* definition = get_protocol_definition(context.protocol_version);
        if (definition && definition->entity_metadata.configuration_registry_data == packet->identifier) {
            minecraft.observe_clocks(packet->payload);
        }
    }

    const bool finish = get_finish_configuration_identifier(context) == packet->identifier;
    auto event = play_event_source.make_received_event(std::move(*packet), context);
    const bool out_of_order = finish && (from_server ? finish_configuration_received : !finish_configuration_received);

    if (out_of_order) {
        event.decode_error = PacketValidationError::InvalidPacketData;
    }

    const bool invalid = event.decode_error.has_value();
    publish_event(std::move(event));

    if (invalid) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Finish Configuration was malformed or out of order.\n";
        handle_inspection_failure();
        return;
    }

    if (!finish) {
        return;
    }

    if (from_server) {
        finish_configuration_received = true;
        SynchronizedOutput(cout) << "[INFO] [Protocol] Server -> client FINISH CONFIGURATION\n";
    } else {
        set_protocol_state(ProtocolState::Play);
        SynchronizedOutput(cout) << "[INFO] [Protocol] Client -> server FINISH CONFIGURATION\nProtocol state: Configuration -> Play\n";
    }
}

void ProxySession::inspect_play_frame(const MinecraftFrame& frame, PacketDirection direction) {
    auto packet = decode_minecraft_packet(frame.packet_data);

    if (!packet) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << get_packet_direction_name(direction) << " Play packet could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    const PacketContext context{client_protocol_version.value_or(-1), protocol_state, direction};
    const auto observed_generation = protocol_generation;
    inspect_play_state_change(*packet, context);

    if (connection_closed || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return;
    }

    auto event = play_event_source.make_received_event(std::move(*packet), context);
    event.protocol_generation = observed_generation;
    const bool decoding_failed = event.decode_error.has_value();
    publish_event(std::move(event));

    if (decoding_failed) {
        handle_inspection_failure();
    }
}

bool ProxySession::inspect_play_state_change(const MinecraftPacket& packet, const PacketContext& context) {
    if (!is_play_state_transition_packet(packet.identifier, context)) {
        return false;
    }

    const bool from_server = context.direction == PacketDirection::ServerToClient;
    const bool unexpected_transition = from_server ? configuration_restart_requested : !configuration_restart_requested;

    if (!packet.payload.empty() || unexpected_transition || interception.head()) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Play Configuration transition was malformed, out of order, or blocked by an active held packet.\n";
        handle_inspection_failure();

        return true;
    }

    interception.clear();
    auto completions = cancel_script_replacements("Configuration restart cancelled the pending replacement.");
    configuration_restart_requested = from_server;

    if (from_server) {
        ++protocol_generation;
        update_protocol_timeout();
        SynchronizedOutput(cout) << "[INFO] [Protocol] Server requested Configuration; awaiting the client's acknowledgement.\n";
    } else {
        finish_configuration_received = false;
        set_protocol_state(ProtocolState::Configuration);
        SynchronizedOutput(cout) << "[INFO] [Protocol] Protocol state: Play -> Configuration\n";
    }

    for (auto& completion : completions) {
        completion(unexpected("Configuration restart cancelled the pending replacement."));
    }

    return true;
}

void ProxySession::disable_frame_inspection() {
    client_frame_inspection_enabled = false;
    server_frame_inspection_enabled = false;
    client_frame_decoder.clear();
    server_frame_decoder.clear();

    if (!connection_closing) {
        cancel_protocol_timeout();
    }

    SynchronizedOutput(cout) << "[WARN] [Protocol] Minecraft packet inspection stopped; traffic will continue to be relayed without inspection.\n";
}

void ProxySession::handle_inspection_failure() {
    if (is_inspection_failure_fatal(proxy_mode)) {
        close_connection();
        return;
    }

    disable_frame_inspection();
}

optional<vector<byte>> ProxySession::process_intercepted_data(span<const byte> plaintext_data, PacketDirection direction) {
    if (connection_closed) {
        return nullopt;
    }

    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& decoder = from_client ? client_frame_decoder : server_frame_decoder;
    const auto& inspection_enabled = from_client ? client_frame_inspection_enabled : server_frame_inspection_enabled;
    const auto direction_name = get_packet_direction_name(direction);

    if (!decoder.append(plaintext_data)) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " Minecraft frame buffer limit reached.\n";
        handle_inspection_failure();

        return nullopt;
    }

    vector<byte> output;

    while (true) {
        const auto decoded_frame = decoder.next_frame();

        if (!decoded_frame) {
            SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();

            return nullopt;
        }

        if (!decoded_frame->has_value()) {
            return output;
        }

        const auto& wire_frame = **decoded_frame;
        const auto frame_state = protocol_state;
        const auto frame_compression = compression_threshold;

        if (const auto& held = interception.head(); held && !interception_context_matches(held->context)) {
            close_connection();

            return nullopt;
        }

        MinecraftFrame decompressed_frame;

        if (frame_compression) {
            auto packet_data = decode_compressed_packet(wire_frame.packet_data, *frame_compression);

            if (!packet_data) {
                SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();

                return nullopt;
            }

            decompressed_frame.packet_data = std::move(*packet_data);
        }

        const auto& packet_frame = frame_compression ? decompressed_frame : wire_frame;

        if (connection_closed || !inspection_enabled) {
            return nullopt;
        }

        if (frame_state != ProtocolState::Play) {
            inspect_frame(packet_frame, direction);

            if (connection_closed || !inspection_enabled) {
                return nullopt;
            }

            const auto encoded_frame = encode_minecraft_frame(wire_frame.packet_data);

            if (!encoded_frame) {
                SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " Minecraft frame could not be encoded.\n";
                close_connection();

                return nullopt;
            }

            output.insert(output.end(), encoded_frame->begin(), encoded_frame->end());
            continue;
        }

        const PacketContext context{client_protocol_version.value_or(-1), frame_state, direction};

        if (!process_play_frame(wire_frame, packet_frame, context, output)) {
            return nullopt;
        }
    }
}

optional<vector<byte>> ProxySession::process_agent_encrypted_data(span<const byte> encrypted_data, PacketDirection direction) {
    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& decryptor = from_client ? agent_client_decryptor : agent_server_decryptor;
    auto& encryptor = outbound(direction).encryptor;
    const auto direction_name = get_packet_direction_name(direction);

    if (!decryptor || !encryptor) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " agent encryption path is missing a cipher.\n";
        close_connection();

        return nullopt;
    }

    auto plaintext = decryptor->process(encrypted_data);

    if (!plaintext) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " agent decryption failed.\n";
        close_connection();

        return nullopt;
    }

    auto forwarded_data = process_intercepted_data(*plaintext, direction);

    if (!forwarded_data || connection_closed) {
        return nullopt;
    }

    auto encrypted_output = encryptor->process(*forwarded_data);

    if (!encrypted_output) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] " << direction_name << " agent re-encryption failed.\n";
        close_connection();

        return nullopt;
    }

    return std::move(*encrypted_output);
}

}
