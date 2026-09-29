#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <system_error>

namespace m1tmc {

class ProxySession : public std::enable_shared_from_this<ProxySession> {
public:
    ProxySession(boost::asio::ip::tcp::socket client_socket, boost::asio::io_context& input_output_context);
    void connect_to_server(const boost::asio::ip::tcp::endpoint& target_endpoint);

private:
    static constexpr std::size_t RELAY_BUFFER_SIZE = 65'536;

    void start_relay();
    void read_from_client();
    void read_from_server();
    void handle_client_read(const boost::system::error_code& error, std::size_t received_byte_count);
    void handle_server_read(const boost::system::error_code& error, std::size_t received_byte_count);
    void handle_server_write(const boost::system::error_code& error, std::size_t transferred_byte_count);
    void handle_client_write(const boost::system::error_code& error, std::size_t transferred_byte_count);
    void close_connection();

    boost::asio::ip::tcp::socket client_socket;
    boost::asio::ip::tcp::socket server_socket;
    std::array<std::byte, RELAY_BUFFER_SIZE> client_receive_buffer{};
    std::array<std::byte, RELAY_BUFFER_SIZE> server_receive_buffer{};
    std::uint64_t client_to_server_byte_count = 0;
    std::uint64_t server_to_client_byte_count = 0;
    bool connection_closed = false;
};

}
