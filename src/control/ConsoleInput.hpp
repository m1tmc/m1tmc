#pragma once

#include <boost/asio/io_context.hpp>

#include <functional>
#include <memory>
#include <string>

namespace m1tmc {

class ConsoleInput {
public:
    ConsoleInput(boost::asio::io_context& context, std::function<void(std::string)> handler);
    ~ConsoleInput();
    ConsoleInput(const ConsoleInput&) = delete;
    ConsoleInput& operator=(const ConsoleInput&) = delete;
    void start();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
