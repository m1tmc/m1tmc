// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalLog.hpp"

#include <chrono>
#include <utility>

namespace m1tmc {

using std::lock_guard;
using std::streamsize;

TerminalLogSnapshot TerminalLog::snapshot() {
    lock_guard lock(mutex);
    TerminalLogSnapshot result{
        {lines.begin(), lines.end()},
        discarded,
        truncated,
        {metadata.begin(), metadata.end()}
    };

    if (!pending.empty()) {
        result.lines.push_back(pending);
        result.metadata.push_back({pending_timestamp, pending_truncated});
    }

    return result;
}

streamsize TerminalLog::xsputn(const char* text, streamsize count) {
    lock_guard lock(mutex);

    for (streamsize index = 0; index < count; ++index) {
        append(text[index]);
    }

    return count;
}

TerminalLog::int_type TerminalLog::overflow(int_type value) {
    if (traits_type::eq_int_type(value, traits_type::eof())) {
        return traits_type::not_eof(value);
    }

    lock_guard lock(mutex);
    append(traits_type::to_char_type(value));

    return value;
}

void TerminalLog::append(char value) {
    if (pending_timestamp == 0) {
        const auto elapsed = std::chrono::system_clock::now().time_since_epoch();
        pending_timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    }

    if (value == '\n') {
        if (lines.size() == MAXIMUM_LOG_LINES) {
            lines.pop_front();
            metadata.pop_front();
            ++discarded;
        }

        lines.push_back(std::move(pending));
        metadata.push_back({pending_timestamp, pending_truncated});

        pending_timestamp = 0;
        pending.clear();
        pending_truncated = false;
    } else if (pending.size() < MAXIMUM_LOG_LINE_CHARACTERS) {
        pending.push_back(value);
    } else if (!pending_truncated) {
        pending_truncated = true;
        ++truncated;
    }
}

}
