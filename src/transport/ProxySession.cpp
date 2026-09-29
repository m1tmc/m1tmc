#include "transport/ProxySession.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "interception/StatusPacketInterceptor.hpp"
#include "protocol/login/LoginPacketEncoder.hpp"
#include "session/UpstreamLoginEncryption.hpp"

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
using std::move;
using std::osyncstream;
using std::size_t;
using std::span;
using std::string_view;
using std::make_shared;
using std::nullopt;
using std::optional;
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

}

ProxySession::ProxySession(tcp::socket client_socket, io_context& input_output_context)
    : client_socket(move(client_socket)), server_socket(input_output_context) {
}

void ProxySession::connect_to_server(const tcp::endpoint& target_endpoint) {
    auto current_session = shared_from_this();

    server_socket.async_connect(target_endpoint, [current_session](const error_code& error) {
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
    auto current_session = shared_from_this();

    client_socket.async_read_some(buffer(client_receive_buffer), [current_session](const error_code& error, size_t received_byte_count) {
        current_session->handle_client_read(error, received_byte_count);
    });
}

void ProxySession::read_from_server() {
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

    inspect_client_data(span(client_receive_buffer.data(), received_byte_count));

    auto current_session = shared_from_this();

    async_write(server_socket, buffer(client_receive_buffer.data(), received_byte_count), [current_session](const error_code& write_error, size_t transferred_byte_count) {
        current_session->handle_server_write(write_error, transferred_byte_count);
    });
}

void ProxySession::handle_server_read(const error_code& error, size_t received_byte_count) {
    if (error) {
        close_connection();
        return;
    }

    const span<const std::byte> received_data(server_receive_buffer.data(), received_byte_count);

    if (protocol_state == ProtocolState::Status) {
        process_server_status_data(received_data);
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
    osyncstream(cout) << "Minecraft frame inspection stopped because the byte stream no longer matched unencrypted Minecraft framing.\n";
}

void ProxySession::disable_frame_inspection_for_encryption() {
    client_frame_inspection_enabled = false;
    server_frame_inspection_enabled = false;
    osyncstream(cout) << "Login encryption enabled. Plaintext frame inspection stopped.\n";
}

void ProxySession::inspect_client_data(span<const std::byte> received_data) {
    if (!client_frame_inspection_enabled) {
        return;
    }

    client_frame_decoder.append(received_data);

    while (client_frame_inspection_enabled) {
        const auto decoded_frame = client_frame_decoder.next_frame();

        if (!decoded_frame) {
            disable_frame_inspection();
            return;
        }

        if (!decoded_frame->has_value()) {
            return;
        }

        const MinecraftFrame& frame = **decoded_frame;

        osyncstream(cout) << "Client -> server Minecraft frame: length=" << frame.packet_data.size() << " bytes.\n";
        inspect_client_frame(frame);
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
            disable_frame_inspection();
            return;
        }

        if (!decoded_frame->has_value()) {
            return;
        }

        const MinecraftFrame& frame = **decoded_frame;

        osyncstream(cout) << "Server -> client Minecraft frame: length=" << frame.packet_data.size() << " bytes.\n";

        if (protocol_state == ProtocolState::Login) {
            inspect_server_login_frame(frame);
        }
    }
}

void ProxySession::close_connection() {
    if (connection_closed) {
        return;
    }

    connection_closed = true;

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
    }
}

void ProxySession::inspect_handshake_frame(const MinecraftFrame& frame) {
    const auto handshake_result = decode_handshake_packet(frame.packet_data);

    if (!handshake_result) {
        osyncstream(cout) << "Handshake inspection failed because the packet was malformed or unsupported.\n";
        disable_frame_inspection();
        return;
    }

    const HandshakePacket& handshake_packet = *handshake_result;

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
}

void ProxySession::inspect_client_status_frame(const MinecraftFrame& frame) {
    const auto packet_type_result = decode_status_packet_type(frame.packet_data);

    if (!packet_type_result) {
        osyncstream(cout) << "Client -> server Status packet could not be decoded.\n";
        return;
    }

    if (*packet_type_result == StatusPacketType::StatusInformation) {
        const auto status_request_result = decode_status_request_packet(frame.packet_data);

        if (!status_request_result) {
            osyncstream(cout) << "Client -> server Status Request was malformed.\n";
            return;
        }

        osyncstream(cout) << "Client -> server STATUS REQUEST\n";
        return;
    }

    const auto ping_result = decode_status_ping_packet(frame.packet_data);

    if (!ping_result) {
        osyncstream(cout) << "Client -> server Status Ping was malformed.\n";
        return;
    }

    osyncstream(cout)
        << "Client -> server STATUS PING\n"
        << "  Payload: " << ping_result->payload << '\n';
}

void ProxySession::forward_server_receive_buffer_to_client(size_t received_byte_count) {
    auto current_session = shared_from_this();

    async_write(client_socket, buffer(server_receive_buffer.data(), received_byte_count), [current_session](const error_code& write_error, size_t transferred_byte_count) {
        current_session->handle_client_write(write_error, transferred_byte_count);
    });
}

void ProxySession::forward_transformed_server_data_to_client(vector<std::byte> transformed_data) {
    auto current_session = shared_from_this();
    auto owned_transformed_data = make_shared<vector<std::byte>>(move(transformed_data));

    async_write(client_socket, buffer(*owned_transformed_data), [current_session, owned_transformed_data](const error_code& write_error, size_t transferred_byte_count) {
        current_session->handle_client_write(write_error, transferred_byte_count);
    });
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
        return;
    }

    if (*packet_identifier == 0x00) {
        const auto login_start = decode_login_start_packet(frame.packet_data);

        if (!login_start) {
            osyncstream(cout) << "Client -> server Login Start was malformed.\n";
            return;
        }

        osyncstream(cout)
            << "Client -> server LOGIN START\n"
            << "  Username: " << login_start->username << '\n'
            << "  UUID:     16 bytes\n";

        return;
    }

    if (*packet_identifier == 0x01) {
        const auto encryption_response = decode_encryption_response_packet(frame.packet_data);

        if (!encryption_response) {
            osyncstream(cout) << "Client -> server Encryption Response was malformed.\n";
            return;
        }

        osyncstream(cout)
            << "Client -> server ENCRYPTION RESPONSE\n"
            << "  Encrypted shared secret: " << encryption_response->encrypted_shared_secret.size() << " bytes\n"
            << "  Encrypted verify token:  " << encryption_response->encrypted_verify_token.size() << " bytes\n";

        disable_frame_inspection_for_encryption();
        return;
    }

    osyncstream(cout) << "Client -> server Login packet: id=" << *packet_identifier << '\n';
}

void ProxySession::inspect_server_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        osyncstream(cout) << "Server -> client Login packet identifier could not be decoded.\n";
        return;
    }

    if (*packet_identifier != 0x01) {
        osyncstream(cout) << "Server -> client Login packet: id=" << *packet_identifier << '\n';
        return;
    }

    const auto encryption_request = decode_encryption_request_packet(frame.packet_data);

    if (!encryption_request) {
        osyncstream(cout) << "Server -> client Encryption Request was malformed.\n";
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
        return;
    }

    const auto encoded_encryption_response = encode_encryption_response_packet(upstream_encryption->encryption_response);

    if (!encoded_encryption_response) {
        osyncstream(cout) << "Prepared upstream Encryption Response could not be encoded.\n";
        return;
    }

    osyncstream(cout)
        << "Prepared upstream online-mode encryption:\n"
        << "  Server hash:             " << upstream_encryption->server_hash << '\n'
        << "  Shared secret:           " << upstream_encryption->shared_secret.size() << " bytes\n"
        << "  Encrypted shared secret: " << upstream_encryption->encryption_response.encrypted_shared_secret.size() << " bytes\n"
        << "  Encrypted verify token:  " << upstream_encryption->encryption_response.encrypted_verify_token.size() << " bytes\n"
        << "  Encryption Response:     " << encoded_encryption_response->size() << " packet bytes\n";

    prepared_upstream_login_encryption = move(*upstream_encryption);
}

}
