// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/components/TuiLayout.hpp"

#include <cstdint>
#include <deque>
#include <mutex>
#include <streambuf>
#include <string>
#include <vector>

namespace m1tmc {

struct TerminalLogSnapshot {
    std::vector<std::string> lines;
    std::uint64_t discarded = 0;
    std::uint64_t truncated = 0;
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
    std::string pending;
    std::uint64_t discarded = 0;
    std::uint64_t truncated = 0;
    bool pending_truncated = false;
};

class TerminalLogView {
public:
    void reset();
    void navigate(int offset, TerminalLog& log);
    void toggle_pause(TerminalLog& log);
    void scroll_to(std::size_t offset);
    TuiPage render(std::size_t rows, TerminalLog& log, std::size_t columns = 120);

private:
    TerminalLogSnapshot frozen;
    std::size_t offset = 0;
    std::size_t detail_offset = 0;
    bool paused = false;
};

}
