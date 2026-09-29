#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

namespace m1tmc {

class ProxyServer {
public:
    ProxyServer(boost::asio::io_context& input_output_context, const boost::asio::ip::tcp::endpoint& listen_endpoint, const boost::asio::ip::tcp::endpoint& target_endpoint);
    void start();

private:
    void accept_client();

    boost::asio::io_context& input_output_context;
    boost::asio::ip::tcp::acceptor acceptor;
    boost::asio::ip::tcp::endpoint target_endpoint;
};

}
