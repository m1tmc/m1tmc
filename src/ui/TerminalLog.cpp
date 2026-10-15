#include "ui/TerminalLog.hpp"
#include "ui/TuiLayout.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::lock_guard;
using std::size_t;
using std::streamsize;
using std::string;
using std::to_string;

namespace {

constexpr size_t MAXIMUM_LOG_LINES = 256;
constexpr size_t MAXIMUM_LOG_LINE_CHARACTERS = 512;

}

TerminalLogSnapshot TerminalLog::snapshot() {
    lock_guard lock(mutex);
    TerminalLogSnapshot result{{lines.begin(), lines.end()}, discarded, truncated};
    if (!pending.empty()) {
        result.lines.push_back(pending);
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
    if (value == '\n') {
        if (lines.size() == MAXIMUM_LOG_LINES) {
            lines.pop_front();
            ++discarded;
        }
        lines.push_back(std::move(pending));
        pending.clear();
        pending_truncated = false;
    } else if (pending.size() < MAXIMUM_LOG_LINE_CHARACTERS) {
        pending.push_back(value);
    } else if (!pending_truncated) {
        pending_truncated = true;
        ++truncated;
    }
}

void TerminalLogView::reset() {
    paused = false;
    offset = 0;
    frozen = {};
}

void TerminalLogView::navigate(int amount, TerminalLog& log) {
    if (!paused) {
        frozen = log.snapshot();
    }
    paused = true;
    const auto maximum = frozen.lines.empty() ? 0 : frozen.lines.size() - 1;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) - amount, 0LL, static_cast<long long>(maximum)));
}

void TerminalLogView::toggle_pause(TerminalLog& log) {
    paused = !paused;
    offset = 0;
    if (paused) {
        frozen = log.snapshot();
    }
}

TuiPage TerminalLogView::render(size_t rows, TerminalLog& log) {
    if (!paused) {
        frozen = log.snapshot();
    }
    TuiPage page;
    page.title = "Logs | " + string(paused ? "paused view; logging continues" : "live tail");
    page.status = {"Application-wide output | includes all sessions", to_string(frozen.lines.size()) + " lines in this view | " + to_string(frozen.discarded) + " older lines discarded | " + to_string(frozen.truncated) + " lines truncated"};
    page.primary.title = "Application output";
    page.primary.wrap = false;
    page.shortcuts = {"Up/Down scroll | PgUp/PgDn page | Space live/pause | Esc packets"};
    page.message = "Displaying retained lines.";
    const size_t count = tui_panel_rows(page, rows);
    offset = std::min(offset, frozen.lines.size() > count ? frozen.lines.size() - count : 0);
    const size_t end = frozen.lines.size() - std::min(offset, frozen.lines.size());
    const size_t first = end > count ? end - count : 0;
    page.primary.lines.assign(frozen.lines.begin() + first, frozen.lines.begin() + end);
    if (frozen.lines.empty()) {
        page.primary.lines = {"No application output retained yet.", "New log lines appear here while the proxy runs. Space resumes a paused view."};
    }
    page.message = "Displaying lines " + to_string(end == 0 ? 0 : first + 1) + '-' + to_string(end) + " of this view.";
    page.actions = {{paused ? "Space Resume live" : "Space Pause view", ' '}};
    return page;
}

}
