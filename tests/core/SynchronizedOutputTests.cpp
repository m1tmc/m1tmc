// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <barrier>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace {

using m1tmc::test::require;

class FailingBuffer : public std::streambuf {
    std::streamsize xsputn(const char*, std::streamsize) override {
        throw std::runtime_error("Output unavailable");
    }
};

void check_concurrent_output() {
    std::ostringstream destination;
    std::barrier start(4);
    std::vector<std::thread> writers;

    for (int writer = 0; writer < 4; ++writer) {
        writers.emplace_back([&, writer] {
            start.arrive_and_wait();

            for (int message = 0; message < 500; ++message) {
                m1tmc::SynchronizedOutput output(destination);
                output << writer << ':';
                std::this_thread::yield();
                output << message << " complete\n";
            }
        });
    }

    for (auto& writer : writers) {
        writer.join();
    }

    std::set<std::string> expected;

    for (int writer = 0; writer < 4; ++writer) {
        for (int message = 0; message < 500; ++message) {
            expected.insert(std::to_string(writer) + ':' + std::to_string(message) + " complete");
        }
    }

    std::istringstream input(destination.str());
    std::string line;

    while (std::getline(input, line)) {
        require(expected.erase(line) == 1, "Concurrent messages must remain complete, unique and uninterleaved.");
    }

    require(expected.empty(), "Concurrent buffered output must deliver every message.");
}

void check_buffering_and_failures() {
    std::ostringstream destination;

    {
        m1tmc::SynchronizedOutput output(destination);
        output << std::hex << 255 << ' ' << std::string(8192, 'x');

        require(destination.str().empty(), "Formatting must complete before a message reaches the destination.");
    }

    require(destination.str() == "ff " + std::string(8192, 'x'), "Destruction must emit the full formatted message, including long messages without a newline.");
    require((destination.flags() & std::ios::basefield) == std::ios::dec, "Message formatting must not change the destination's formatting state.");

    FailingBuffer buffer;
    std::ostream unavailable(&buffer);

    {
        m1tmc::SynchronizedOutput output(unavailable);
        output << "unavailable destination";
    }

    m1tmc::SynchronizedOutput(destination) << " recovered";

    require(destination.str().ends_with(" recovered"), "A failing sink must not throw from destruction or retain the output lock.");
}

}

int main() {
    try {
        check_concurrent_output();
        check_buffering_and_failures();

        std::cout << "PASS: synchronized buffered output and sink failure handling\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';

        return 1;
    }
}
