#pragma once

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
    std::vector<std::string> recent();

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
    void toggle(TerminalLog& log);
    void navigate(int offset, TerminalLog& log);
    void toggle_pause(TerminalLog& log);
    std::vector<std::string> render(std::vector<std::string> screen, TerminalLog& log);
    bool visible = false;

private:
    TerminalLogSnapshot frozen;
    std::size_t offset = 0;
    bool paused = false;
};

}
