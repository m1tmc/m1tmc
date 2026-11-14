// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "agent/AgentKey.hpp"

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
    using KeyHandler = std::function<bool(AgentKey)>;

    AgentKeyReceiver(boost::asio::io_context& input_output_context, std::filesystem::path socket_path, KeyHandler key_handler,
        std::chrono::milliseconds registration_timeout = std::chrono::seconds(2), std::size_t maximum_connections = 16);
    ~AgentKeyReceiver();
    AgentKeyReceiver(const AgentKeyReceiver&) = delete;
    AgentKeyReceiver& operator=(const AgentKeyReceiver&) = delete;
    using InputHandler = std::function<AgentInputControl(const AgentInput&)>;
    void set_input_handler(InputHandler handler);
    using InputStatusHandler = std::function<bool(const AgentInputStatus&)>;
    void set_input_status_handler(InputStatusHandler handler);
    void start();
    void stop();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
