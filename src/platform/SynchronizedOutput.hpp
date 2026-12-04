// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <mutex>
#include <ostream>
#include <sstream>

namespace m1tmc {

class SynchronizedOutput : public std::ostringstream {
public:
    explicit SynchronizedOutput(std::ostream& destination) : destination(destination.rdbuf()) {
    }

    ~SynchronizedOutput() override {
        try {
            const auto text = view();
            const std::lock_guard lock(output_mutex);

            if (destination) {
                destination->sputn(text.data(), static_cast<std::streamsize>(text.size()));
            }
        } catch (...) {
        }
    }

private:
    inline static std::mutex output_mutex;
    std::streambuf* destination;
};

}
