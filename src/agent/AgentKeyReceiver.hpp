#pragma once

#include "crypto/MinecraftSharedSecret.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/local/stream_protocol.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>

namespace m1tmc {

class AgentKeyReceiver {
public:
    using KeyHandler = std::function<void(std::uint64_t, MinecraftSharedSecret)>;

    AgentKeyReceiver(boost::asio::io_context& input_output_context, std::filesystem::path socket_path, KeyHandler key_handler);
    ~AgentKeyReceiver();
    void start();

private:
    void accept_connection();

    std::filesystem::path socket_path;
    boost::asio::local::stream_protocol::acceptor acceptor;
    KeyHandler key_handler;
};

}
