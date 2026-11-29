// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <streambuf>
#include <string>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_LOG_LINES = 256;
inline constexpr std::size_t MAXIMUM_LOG_LINE_CHARACTERS = 8192;

struct TerminalLogMetadata {
    std::int64_t timestamp_unix_ms = 0;
    bool truncated = false;
};

struct TerminalLogSnapshot {
    std::vector<std::string> lines;
    std::uint64_t discarded = 0;
    std::uint64_t truncated = 0;
    std::vector<TerminalLogMetadata> metadata;
};

class TerminalLog : public std::streambuf {
public:
    TerminalLogSnapshot snapshot();

protected:
    std::streamsize xsputn(const char* text, std::streamsize count) override;
    int_type overflow(int_type value) override;

private:
    void append(char value);

    std::mutex mutex;
    std::deque<std::string> lines;
    std::deque<TerminalLogMetadata> metadata;

    std::int64_t pending_timestamp = 0;
    std::string pending;

    std::uint64_t discarded = 0;
    std::uint64_t truncated = 0;
    bool pending_truncated = false;
};

}
