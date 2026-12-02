// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalLogView.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::size_t;
using std::string;
using std::to_string;

namespace {

string folded(string value) {
    for (auto& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character += 'a' - 'A';
        }
    }

    return value;
}

TuiTone severity_tone(const string& line) {
    if (line.starts_with("[ERROR]") || line.starts_with("ERROR:")) {
        return TuiTone::Error;
    }

    if (line.starts_with("[WARN]") || line.starts_with("WARNING:") || line.starts_with("WARN:")) {
        return TuiTone::Modified;
    }

    if (line.starts_with("[INFO]") || line.starts_with("INFO:")) {
        return TuiTone::Field;
    }

    return TuiTone::Data;
}

}

void TerminalLogView::reset() {
    paused = false;
    offset = 0;
    detail_offset = 0;
    frozen = {};
    filter.clear();
    severity = '1';
}

void TerminalLogView::navigate(int amount, TerminalLog& log) {
    if (!paused) {
        frozen = log.snapshot();
    }

    paused = true;
    detail_offset = 0;

    const auto matches = matching_rows();
    const auto maximum = matches.empty() ? 0 : matches.size() - 1;
    const auto requested = static_cast<long long>(offset) - amount;
    offset = static_cast<size_t>(std::clamp(requested, 0LL, static_cast<long long>(maximum)));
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

void TerminalLogView::set_filter(string value) {
    filter = std::move(value);
    offset = 0;
    detail_offset = 0;
}

void TerminalLogView::set_severity(unsigned char value) {
    if (value >= '1' && value <= '3') {
        severity = value;
        offset = 0;
        detail_offset = 0;
    }
}

std::vector<size_t> TerminalLogView::matching_rows() const {
    std::vector<size_t> result;
    const auto query = folded(filter);

    for (size_t index = 0; index < frozen.lines.size(); ++index) {
        const auto tone = severity_tone(frozen.lines[index]);

        if (
            (severity == '3' && tone != TuiTone::Error) ||
            (severity == '2' && tone != TuiTone::Error && tone != TuiTone::Modified)
        ) {
            continue;
        }

        if (query.empty() || folded(frozen.lines[index]).contains(query)) {
            result.push_back(index);
        }
    }

    return result;
}

string TerminalLogView::copy_selection() const {
    const auto matches = matching_rows();

    if (matches.empty() || offset >= matches.size()) {
        return {};
    }

    const auto index = matches[matches.size() - 1 - offset];
    const auto& metadata = frozen.metadata[index];
    string result = tui_timestamp(metadata.timestamp_unix_ms * 1000) + " " + frozen.lines[index];

    if (metadata.truncated) {
        result += community_messages().text("tui.terminallog.message_truncated_at_retention_limit");
    }

    return result;
}

TuiPage TerminalLogView::render(size_t rows, TerminalLog& log, size_t columns) {
    if (!paused) {
        frozen = log.snapshot();
        detail_offset = 0;
    }

    const auto matches = matching_rows();

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused;
    page.stacked = columns < 110;
    page.primary_columns = columns * 60 / 100;
    page.title = (paused ? community_messages().text("tui.terminallog.logs_paused_view_logging_continues") : community_messages().text("tui.terminallog.logs_live_tail"));
    page.status = {
        community_messages().text("tui.terminallog.retained_limit_256_x_8_kib_discarded_truncated", {{"matches_count", to_string(matches.size())}, {"frozen_lines_count", to_string(frozen.lines.size())}, {"frozen_discarded", to_string(frozen.discarded)}, {"frozen_truncated", to_string(frozen.truncated)}})
    };

    if (!filter.empty()) {
        page.status.push_back(community_messages().text("tui.terminallog.filter", {{"filter", filter}}));
    }

    page.sections = {
        {community_messages().text("tui.terminallog.1_all_output"), '1', true, severity == '1'},
        {community_messages().text("tui.terminallog.2_warnings_errors"), '2', true, severity == '2'},
        {community_messages().text("tui.terminallog.3_errors"), '3', true, severity == '3'}
    };

    page.primary.title = community_messages().text("tui.terminallog.application_output_all_connections");
    page.primary.heading = community_messages().text("tui.terminallog.time_utc_level_message_category");
    page.primary.wrap = false;
    page.primary.focused = true;
    page.primary.selectable = !matches.empty();
    page.primary.follow_selection = !paused;

    offset = std::min(offset, matches.empty() ? size_t{0} : matches.size() - 1);

    for (const auto index : matches) {
        const auto& line = frozen.lines[index];
        const auto tone = severity_tone(line);
        string level = "--";

        if (tone == TuiTone::Error) {
            level = "ERROR";
        } else if (tone == TuiTone::Modified) {
            level = "WARN";
        } else if (tone == TuiTone::Field) {
            level = "INFO";
        }

        const auto timestamp = tui_timestamp(frozen.metadata[index].timestamp_unix_ms * 1000, false);
        page.primary.lines.push_back(timestamp + "  " + level + string(8 - level.size(), ' ') + line);
        page.primary.styles.push_back({
            {14, level.size(), tone},
            {22, line.size(), tone},
            {0, 12, TuiTone::Muted}
        });
    }

    if (matches.empty()) {
        page.primary.lines = {frozen.lines.empty() ? community_messages().text("tui.terminallog.no_application_output_retained_yet") : community_messages().text("tui.terminallog.no_retained_messages_match_use_1_all_output_or")};
        page.primary.heading.clear();
        page.primary.compact = true;
        page.resizable = false;
    } else {
        const auto selected = matches.size() - 1 - offset;
        const auto index = matches[selected];
        const auto& metadata = frozen.metadata[index];

        page.primary.selected = selected;
        page.secondary.title = community_messages().text("tui.terminallog.selected_message", {{"metadata_timestamp_unix_ms", tui_timestamp(metadata.timestamp_unix_ms * 1000)}});
        page.secondary.offset = detail_offset;
        page.secondary.lines = wrap_terminal_lines(frozen.lines[index], MAXIMUM_PANEL_LINE_CHARACTERS);

        if (metadata.truncated) {
            page.secondary.lines.push_back(community_messages().text("tui.terminallog.message_truncated_at_8_kib_retention_limit"));
        }

        for (const auto& line : page.secondary.lines) {
            page.secondary.styles.push_back({{0, line.size(), page.primary.styles[selected].front().tone}});
        }

        page.primary_rows = std::min(size_t{8}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2));
    }

    page.shortcuts = {community_messages().text("tui.terminallog.arrows_wheel_select_pgup_pgdn_page_details_esc_packets")};
    page.actions = {
        {paused ? community_messages().text("tui.terminallog.space_resume_live") : community_messages().text("tui.terminallog.space_pause_view"), ' '},
        {community_messages().text("tui.terminallog.filter_2"), '/'},
        {community_messages().text("tui.terminallog.x_clear_filter"), 'x', !filter.empty()},
        {community_messages().text("tui.terminallog.y_copy_message"), 'y', !matches.empty()}
    };

    return page;
}

}
