#include "transport/ProxySession.hpp"

#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"
#include "interception/StatusPacketInterceptor.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "transport/ProxyPolicy.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>
#include <syncstream>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::cout;
using std::int32_t;
using std::move;
using std::nullopt;
using std::optional;
using std::osyncstream;
using std::size_t;
using std::span;
using std::string_view;
using std::vector;

namespace {

constexpr string_view STATUS_DESCRIPTION_OVERRIDE = "Intercepted by m1tmc";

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

    const span<const byte> packet_data(initial_client_data_buffer.data() + packet_length.encoded_byte_count, packet_data_size);
    const auto handshake_result = decode_handshake_packet(packet_data);
    if (!handshake_result) {
        osyncstream(cout) << "Initial Minecraft Handshake could not be decoded.\n";
        close_connection();
        return;
    }

    MinecraftFrame handshake_frame{vector<byte>(packet_data.begin(), packet_data.end())};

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

    osyncstream(cout)
        << "Rewritten upstream Handshake:\n"
        << "  Server address: " << rewritten_handshake.server_address << '\n'
        << "  Server port:    " << rewritten_handshake.server_port << '\n';

    initial_client_data_buffer.clear();
    forward_to_server(move(transformed_data));
}

void ProxySession::disable_frame_inspection() {
    client_frame_inspection_enabled = false;
    server_frame_inspection_enabled = false;
    osyncstream(cout) << "Minecraft packet inspection stopped; traffic will continue to be relayed without inspection.\n";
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
    decoder.append(received_data);

    while (inspection_enabled) {
        const auto decoded_frame = decoder.next_frame();
        if (!decoded_frame) {
            osyncstream(cout) << direction_name << " Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return;
        }
        if (!decoded_frame->has_value()) {
            return;
        }

        const auto& wire_frame = **decoded_frame;
        if (protocol_state != ProtocolState::Play) {
            osyncstream(cout) << direction_name << " Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";
        }

        MinecraftFrame decompressed_frame;
        if (compression_threshold) {
            auto packet_data = decode_compressed_packet(wire_frame.packet_data, *compression_threshold);
            if (!packet_data) {
                osyncstream(cout) << direction_name << " compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();
                return;
            }
            decompressed_frame.packet_data = move(*packet_data);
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
            }
            return;
        case ProtocolState::Status:
            if (from_client) {
                inspect_client_status_frame(frame);
            } else {
                inspect_server_status_frame(frame);
            }
            return;
        case ProtocolState::Login:
            if (from_client) {
                inspect_client_login_frame(frame);
            } else {
                inspect_server_login_frame(frame);
            }
            return;
        case ProtocolState::Configuration:
            if (from_client) {
                inspect_client_configuration_frame(frame);
            } else {
                inspect_server_configuration_frame(frame);
            }
            return;
        case ProtocolState::Play:
            inspect_play_frame(frame, direction);
            return;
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
            << "  Use m1tmc protocol-coverage --list-protocols to list supported versions.\n";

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

void ProxySession::process_server_status_data(span<const byte> received_data) {
    server_frame_decoder.append(received_data);

    vector<byte> transformed_data;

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

    forward_to_client(move(transformed_data));
}

optional<vector<byte>> ProxySession::process_server_status_frame(const MinecraftFrame& frame) {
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

void ProxySession::inspect_client_configuration_frame(const MinecraftFrame& frame) {
    const PacketContext context{client_protocol_version.value_or(-1), ProtocolState::Configuration, PacketDirection::ClientToServer};
    const auto expected_identifier = get_finish_configuration_identifier(context);
    const auto packet_identifier = decode_configuration_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Client -> server Configuration packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (!expected_identifier || *packet_identifier != *expected_identifier) {
        return;
    }

    const auto finish_configuration = decode_finish_configuration_packet(frame.packet_data, context);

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

    const PacketContext context{client_protocol_version.value_or(-1), protocol_state, direction};
    auto event = play_event_source.make_event(move(*packet), context, play_packet_transform_config, false);
    const bool decoding_failed = event.decode_error.has_value();
    publish_event(move(event));
    if (decoding_failed) {
        handle_inspection_failure();
    }
}

void ProxySession::handle_inspection_failure() {
    if (is_inspection_failure_fatal(proxy_mode)) {
        close_connection();
        return;
    }

    disable_frame_inspection();
}

void ProxySession::inspect_server_configuration_frame(const MinecraftFrame& frame) {
    const PacketContext context{client_protocol_version.value_or(-1), ProtocolState::Configuration, PacketDirection::ServerToClient};
    const auto expected_identifier = get_finish_configuration_identifier(context);
    observe_fingerprint(frame);
    const auto packet_identifier = decode_configuration_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Server -> client Configuration packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    if (!expected_identifier || *packet_identifier != *expected_identifier) {
        return;
    }

    const auto finish_configuration = decode_finish_configuration_packet(frame.packet_data, context);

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

optional<vector<byte>> ProxySession::process_intercepted_data(span<const byte> plaintext_data, PacketDirection direction) {
    if (connection_closed) {
        return nullopt;
    }
    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& decoder = from_client ? client_frame_decoder : server_frame_decoder;
    const auto& inspection_enabled = from_client ? client_frame_inspection_enabled : server_frame_inspection_enabled;
    const auto direction_name = get_packet_direction_name(direction);
    decoder.append(plaintext_data);
    vector<byte> output;

    while (true) {
        const auto decoded_frame = decoder.next_frame();
        if (!decoded_frame) {
            osyncstream(cout) << direction_name << " Minecraft frame stream could not be decoded.\n";
            handle_inspection_failure();
            return nullopt;
        }
        if (!decoded_frame->has_value()) {
            return output;
        }

        const auto& wire_frame = **decoded_frame;
        const auto frame_state = protocol_state;
        const auto frame_compression = compression_threshold;
        if (frame_state != ProtocolState::Play && interception.blocks(direction)) {
            close_connection();
            return nullopt;
        }

        MinecraftFrame decompressed_frame;
        if (frame_compression) {
            auto packet_data = decode_compressed_packet(wire_frame.packet_data, *frame_compression);
            if (!packet_data) {
                osyncstream(cout) << direction_name << " compressed Minecraft packet could not be decoded.\n";
                handle_inspection_failure();
                return nullopt;
            }
            decompressed_frame.packet_data = move(*packet_data);
        }
        const auto& packet_frame = frame_compression ? decompressed_frame : wire_frame;
        if (connection_closed || !inspection_enabled) {
            return nullopt;
        }

        if (frame_state != ProtocolState::Play) {
            osyncstream(cout) << direction_name << " Minecraft frame: length=" << wire_frame.packet_data.size() << " bytes.\n";
            inspect_frame(packet_frame, direction);
            if (connection_closed || !inspection_enabled) {
                return nullopt;
            }

            const auto encoded_frame = encode_minecraft_frame(wire_frame.packet_data);
            if (!encoded_frame) {
                osyncstream(cout) << direction_name << " Minecraft frame could not be encoded.\n";
                close_connection();
                return nullopt;
            }
            output.insert(output.end(), encoded_frame->begin(), encoded_frame->end());
            continue;
        }

        const PacketContext context{client_protocol_version.value_or(-1), frame_state, direction};
        if (!transform_play_frame(wire_frame, packet_frame, context, frame_compression, output)) {
            return nullopt;
        }
    }
}

optional<vector<byte>> ProxySession::process_agent_encrypted_data(span<const byte> encrypted_data, PacketDirection direction) {
    const bool from_client = direction == PacketDirection::ClientToServer;
    auto& decryptor = from_client ? agent_client_decryptor : agent_server_decryptor;
    auto& encryptor = from_client ? agent_server_encryptor : agent_client_encryptor;
    const auto direction_name = get_packet_direction_name(direction);
    if (!decryptor || !encryptor) {
        osyncstream(cout) << direction_name << " agent encryption path is missing a cipher.\n";
        close_connection();
        return nullopt;
    }

    auto plaintext = decryptor->process(encrypted_data);
    if (!plaintext) {
        osyncstream(cout) << direction_name << " agent decryption failed.\n";
        close_connection();
        return nullopt;
    }

    auto forwarded_data = process_intercepted_data(*plaintext, direction);
    if (!forwarded_data) {
        return nullopt;
    }

    auto encrypted_output = encryptor->process(*forwarded_data);
    if (!encrypted_output) {
        osyncstream(cout) << direction_name << " agent re-encryption failed.\n";
        close_connection();
        return nullopt;
    }
    return move(*encrypted_output);
}

}
