#include "ui/TerminalLog.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::lock_guard;
using std::size_t;
using std::streamsize;
using std::string;
using std::to_string;
using std::vector;

TerminalLogSnapshot TerminalLog::snapshot() {
    lock_guard lock(mutex);
    TerminalLogSnapshot result{{lines.begin(), lines.end()}, discarded, truncated};
    if (!pending.empty()) result.lines.push_back(pending);
    return result;
}

vector<string> TerminalLog::recent() {
    lock_guard lock(mutex);
    vector<string> result;
    const size_t first = lines.size() > 3 ? lines.size() - 3 : 0;
    for (size_t index = first; index < lines.size(); ++index) result.push_back(lines[index]);
    if (!pending.empty()) result.push_back(pending);
    return result;
}

streamsize TerminalLog::xsputn(const char* text, streamsize count) {
    lock_guard lock(mutex);
    for (streamsize index = 0; index < count; ++index) append(text[index]);
    return count;
}

TerminalLog::int_type TerminalLog::overflow(int_type value) {
    if (traits_type::eq_int_type(value, traits_type::eof())) return traits_type::not_eof(value);
    lock_guard lock(mutex);
    append(traits_type::to_char_type(value));
    return value;
}

void TerminalLog::append(char value) {
    if (value == '\n') {
        if (lines.size() == 256) {
            lines.pop_front();
            ++discarded;
        }
        lines.push_back(std::move(pending));
        pending.clear();
        pending_truncated = false;
    } else if (pending.size() < 512) pending.push_back(value);
    else if (!pending_truncated) {
        pending_truncated = true;
        ++truncated;
    }
}

void TerminalLogView::toggle(TerminalLog& log) {
    visible = !visible;
    paused = false;
    offset = 0;
    frozen = {};
    if (visible) frozen = log.snapshot();
}

void TerminalLogView::navigate(int amount, TerminalLog& log) {
    if (!paused) frozen = log.snapshot();
    paused = true;
    const auto maximum = frozen.lines.empty() ? 0 : frozen.lines.size() - 1;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) - amount, 0LL, static_cast<long long>(maximum)));
}

void TerminalLogView::toggle_pause(TerminalLog& log) {
    paused = !paused;
    offset = 0;
    if (paused) frozen = log.snapshot();
}

vector<string> TerminalLogView::render(vector<string> screen, TerminalLog& log) {
    if (screen.size() < 24) return screen;
    if (!paused) frozen = log.snapshot();
    screen[0] = "m1tmc | LOGS | " + string(paused ? "PAUSED VIEW (logging continues)" : "LIVE TAIL");
    screen[2] = to_string(frozen.lines.size()) + " lines retained | " + to_string(frozen.discarded) + " older lines discarded | " + to_string(frozen.truncated) + " lines truncated";
    screen[3] = "256 completed lines maximum, 512 characters per line. Up/k reads older lines.";
    const size_t count = screen.size() - 6;
    const size_t end = frozen.lines.size() - std::min(offset, frozen.lines.size());
    const size_t first = end > count ? end - count : 0;
    for (size_t row = 0; row < count; ++row) screen[4 + row] = first + row < end ? frozen.lines[first + row] : "";
    screen[screen.size() - 2] = "Displaying lines " + to_string(end == 0 ? 0 : first + 1) + "-" + to_string(end) + " of this view.";
    screen.back() = "j/k scroll | PgUp/PgDn page | Space live/pause | g back | Esc packets | q quit";
    return screen;
}

}
