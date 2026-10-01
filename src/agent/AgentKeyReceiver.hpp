#pragma once

#include "crypto/MinecraftSharedSecret.hpp"

#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>

namespace m1tmc {

class AgentKeyReceiver {
public:
    using KeyHandler = std::function<void(std::uint64_t, MinecraftSharedSecret)>;

    AgentKeyReceiver(boost::asio::io_context& input_output_context, std::filesystem::path socket_path, KeyHandler key_handler, std::chrono::milliseconds read_timeout = std::chrono::milliseconds(2000), std::size_t maximum_connections = 16);
    ~AgentKeyReceiver();
    AgentKeyReceiver(const AgentKeyReceiver&) = delete;
    AgentKeyReceiver& operator=(const AgentKeyReceiver&) = delete;
    void start();
    void stop();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
