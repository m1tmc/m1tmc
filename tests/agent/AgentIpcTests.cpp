// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "codec/Hex.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>

#include <algorithm>
#include <iostream>
#include <thread>

int main(int count, char** arguments) {
    using m1tmc::test::require;
    require(count == 2, "Native IPC fixture requires a socket path.");
    boost::asio::io_context context;
    unsigned int registrations = 0;
    m1tmc::AgentKeyReceiver receiver(context, arguments[1], [&](m1tmc::AgentKey key) {
        ++registrations;
        require(std::ranges::all_of(key.shared_secret, [](std::byte value) { return value == std::byte{0x5A}; }), "Native IPC must preserve the login secret.");
        std::string fingerprint;
        m1tmc::append_hex(fingerprint, key.fingerprint);
        std::cout << fingerprint << std::endl;
        return true;
    });
    receiver.start();
    std::thread worker([&] { context.run(); });
    std::cout << "READY" << std::endl;
    std::string command;
    std::getline(std::cin, command);
    boost::asio::post(context, [&] { receiver.stop(); });
    worker.join();
    require(command == "STOP" && registrations == 1, "The real agent must register exactly one login secret with the native receiver.");
}
