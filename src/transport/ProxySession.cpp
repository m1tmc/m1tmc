#include "transport/ProxySession.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/status/StatusPacketEncoder.hpp"
#include "protocol/status/StatusResponseModifier.hpp"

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

void ProxySession::inspect_client_data(span<const std::byte> received_data) {
    if (!client_frame_inspection_enabled) {
        return;
    }

    const auto decoded_frames = client_frame_decoder.consume(received_data);

    if (!decoded_frames) {
        disable_frame_inspection();
        return;
    }

    for (const MinecraftFrame& frame : *decoded_frames) {
        osyncstream(cout) << "Client -> server Minecraft frame: length=" << frame.packet_data.size() << " bytes.\n";
        inspect_client_frame(frame);
    }
}

void ProxySession::inspect_server_data(span<const std::byte> received_data) {
    if (!server_frame_inspection_enabled) {
        return;
    }

    const auto decoded_frames = server_frame_decoder.consume(received_data);

    if (!decoded_frames) {
        disable_frame_inspection();
        return;
    }

    for (const MinecraftFrame& frame : *decoded_frames) {
        osyncstream(cout) << "Server -> client Minecraft frame: length=" << frame.packet_data.size() << " bytes.\n";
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
    const auto decoded_frames = server_frame_decoder.consume(received_data);

    if (!decoded_frames) {
        osyncstream(cout) << "Server -> client Status frame stream could not be decoded.\n";
        close_connection();
        return;
    }

    if (decoded_frames->empty()) {
        read_from_server();
        return;
    }

    vector<std::byte> transformed_data;

    for (const MinecraftFrame& frame : *decoded_frames) {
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

    const auto modified_status_response = replace_status_response_description(*status_response_result, STATUS_DESCRIPTION_OVERRIDE);

    if (!modified_status_response) {
        osyncstream(cout) << "Server -> client Status Response could not be modified.\n";
        return nullopt;
    }

    const auto encoded_status_response = encode_status_response_packet(*modified_status_response);

    if (!encoded_status_response) {
        osyncstream(cout) << "Modified Status Response could not be encoded.\n";
        return nullopt;
    }

    osyncstream(cout)
        << "  Modified JSON: " << modified_status_response->response_json << '\n';

    return *encoded_status_response;
}

}
