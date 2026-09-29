#include "transport/ProxySession.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>

#include <iostream>
#include <span>
#include <syncstream>
#include <utility>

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

    inspect_server_data(span(server_receive_buffer.data(), received_byte_count));

    auto current_session = shared_from_this();

    async_write(client_socket, buffer(server_receive_buffer.data(), received_byte_count), [current_session](const error_code& write_error, size_t transferred_byte_count) {
        current_session->handle_client_write(write_error, transferred_byte_count);
    });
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

}
