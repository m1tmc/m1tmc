// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <iostream>
#include <stdexcept>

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
    javascript = std::make_shared<JavaScriptRuntime>(limits, ++javascript_generation);
    const auto started = javascript->start();

    if (!started) {
        throw std::runtime_error("Could not start JavaScript: " + started.error());
    }

    const auto loaded = javascript->load_file(*options.script_path).get();

    if (!loaded) {
        throw std::runtime_error("Could not load JavaScript: " + loaded.error());
    }

    m1tmc::SynchronizedOutput(std::cout) << "[INFO] [Script] JavaScript loaded: " << options.script_path->string() << '\n';

    javascript_reporter = [owner = std::weak_ptr<JavaScriptRuntime>(javascript), output = std::make_shared<JavaScriptOutputState>()] {
        const auto runtime = owner.lock();

        if (!runtime) {
            return;
        }

        for (const auto& message : runtime->take_messages()) {
            m1tmc::SynchronizedOutput(std::cout) << (message.error ? "[ERROR] [Script] JavaScript error: " : "[INFO] [Script] JavaScript: ") << message.text << '\n';
        }

        const auto status = runtime->snapshot();

        if (status.dropped_packets != output->dropped_packets || status.dropped_messages != output->dropped_messages) {
            m1tmc::SynchronizedOutput(std::cout) << "[WARN] [Script] JavaScript dropped events: " << status.dropped_packets << "; dropped log messages: " << status.dropped_messages
                                        << ". Proxy forwarding is unchanged.\n";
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
