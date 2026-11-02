// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalLog.hpp"

#include "ui/components/TuiLayout.hpp"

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
    detail_offset = 0;
    frozen = {};
}

void TerminalLogView::navigate(int amount, TerminalLog& log) {
    if (!paused) {
        frozen = log.snapshot();
    }
    paused = true;
    detail_offset = 0;
    const auto maximum = frozen.lines.empty() ? 0 : frozen.lines.size() - 1;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) - amount, 0LL, static_cast<long long>(maximum)));
}

void TerminalLogView::toggle_pause(TerminalLog& log) {
    paused = !paused;
    offset = 0;
    detail_offset = 0;
    if (paused) {
        frozen = log.snapshot();
    }
}

void TerminalLogView::scroll_to(size_t offset) {
    if (offset != detail_offset) {
        paused = true;
    }
    detail_offset = offset;
}

TuiPage TerminalLogView::render(size_t rows, TerminalLog& log, size_t columns) {
    if (!paused) {
        frozen = log.snapshot();
        detail_offset = 0;
    }
    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.stacked = columns < 110;
    page.primary_columns = columns * 60 / 100;
    page.title = "Logs | " + string(paused ? "paused view; logging continues" : "live tail");
    page.status = {to_string(frozen.lines.size()) + " lines in this view | " + to_string(frozen.discarded) + " older lines discarded | " +
        to_string(frozen.truncated) + " lines truncated"};
    page.primary.title = "Proxy output (all connections)";
    page.primary.heading = "LEVEL   OUTPUT";
    page.primary.wrap = false;
    page.primary.focused = true;
    page.primary.selectable = !frozen.lines.empty();
    page.primary.follow_selection = !paused;
    offset = std::min(offset, frozen.lines.empty() ? size_t{0} : frozen.lines.size() - 1);
    for (const auto& line : frozen.lines) {
        string level = "--";
        TuiTone tone = TuiTone::Data;
        if (line.starts_with("[ERROR]") || line.starts_with("ERROR:")) {
            level = "ERROR";
            tone = TuiTone::Error;
        } else if (line.starts_with("[WARN]") || line.starts_with("WARNING:") || line.starts_with("WARN:")) {
            level = "WARN";
            tone = TuiTone::Modified;
        } else if (line.starts_with("[INFO]") || line.starts_with("INFO:")) {
            level = "INFO";
            tone = TuiTone::Field;
        }
        page.primary.lines.push_back(level + string(8 - level.size(), ' ') + line);
        page.primary.styles.push_back({{0, level.size(), tone}, {8, line.size(), tone}});
    }
    if (frozen.lines.empty()) {
        page.primary.lines = {"No application output retained yet."};
        page.primary.heading.clear();
        page.primary.compact = true;
        page.resizable = false;
    } else {
        const auto selected = frozen.lines.size() - 1 - offset;
        page.primary.selected = selected;
        page.secondary.title = "Selected output line | read-only";
        page.secondary.offset = detail_offset;
        page.secondary.lines = wrap_terminal_lines(frozen.lines[selected], 4096);
        for (const auto& line : page.secondary.lines) {
            page.secondary.styles.push_back({{0, line.size(), page.primary.styles[selected].front().tone}});
        }
        page.primary_rows = std::min(size_t{8}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2));
    }
    page.shortcuts = {"Arrows select | PgUp/PgDn page | [ ] details | Space live/pause | Esc packets"};
    page.actions = {{paused ? "Space Resume live" : "Space Pause view", ' '}};
    return page;
}

}
