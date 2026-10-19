#include "app/ConnectionService.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <syncstream>

namespace m1tmc {

namespace {

struct JavaScriptOutputState {
    std::uint64_t dropped_packets = 0;
    std::uint64_t dropped_messages = 0;
};

}

void ConnectionService::start_javascript() {
    if (!options.script_path) {
        return;
    }
#ifdef M1TMC_HAS_JAVASCRIPT
    const JavaScriptLimits limits;
    std::ifstream input(*options.script_path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Could not open JavaScript file: " + options.script_path->string());
    }
    std::string source(limits.source_bytes + 1, '\0');
    input.read(source.data(), static_cast<std::streamsize>(source.size()));
    source.resize(static_cast<std::size_t>(input.gcount()));
    if (input.bad() || !input.eof() || source.size() > limits.source_bytes) {
        throw std::runtime_error("JavaScript file could not be read or exceeds the 256 KiB source limit.");
    }
    javascript = std::make_shared<JavaScriptRuntime>(limits, ++javascript_generation);
    const auto started = javascript->start();
    if (!started) {
        throw std::runtime_error("Could not start JavaScript: " + started.error());
    }
    const auto loaded = javascript->load(std::move(source), options.script_path->string()).get();
    if (!loaded) {
        throw std::runtime_error("Could not load JavaScript: " + loaded.error());
    }
    std::osyncstream(std::cout) << "JavaScript loaded: " << options.script_path->string() << '\n';
    javascript_reporter = [owner = std::weak_ptr<JavaScriptRuntime>(javascript), output = std::make_shared<JavaScriptOutputState>()] {
        const auto runtime = owner.lock();
        if (!runtime) {
            return;
        }
        for (const auto& message : runtime->take_messages()) {
            std::osyncstream(std::cout) << (message.error ? "JavaScript error: " : "JavaScript: ") << message.text << '\n';
        }
        const auto status = runtime->snapshot();
        if (status.dropped_packets != output->dropped_packets || status.dropped_messages != output->dropped_messages) {
            std::osyncstream(std::cout) << "JavaScript dropped events: " << status.dropped_packets
                << "; dropped log messages: " << status.dropped_messages << ". Proxy forwarding is unchanged.\n";
            output->dropped_packets = status.dropped_packets;
            output->dropped_messages = status.dropped_messages;
        }
    };
#else
    throw std::runtime_error("This build has JavaScript disabled. Rebuild with M1TMC_BUILD_JAVASCRIPT=ON.");
#endif
}

void ConnectionService::report_javascript() {
    if (javascript_reporter) {
        javascript_reporter();
    }
}

void ConnectionService::stop_javascript() {
    ++javascript_generation;
#ifdef M1TMC_HAS_JAVASCRIPT
    if (javascript) {
        javascript->close();
    }
#endif
}

}
