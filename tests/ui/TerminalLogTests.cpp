// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/terminal/TerminalLogView.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <ostream>
#include <thread>

namespace m1tmc::test::tui {

using m1tmc::test::render_test_page;

using std::string;
using std::vector;

void test_log_filters_and_concurrent_retention() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    std::vector<std::thread> writers;

    for (int worker = 0; worker < 4; ++worker) {
        writers.emplace_back([&output, worker] {
            for (int index = 0; index < 200; ++index) {
                m1tmc::SynchronizedOutput(output) << "[INFO] [Worker] " << worker << ':' << index << " complete\n";
            }
        });
    }
    for (auto& writer : writers) {
        writer.join();
    }

    const auto retained = log.snapshot();

    require(
        retained.lines.size() == 256 &&
        retained.metadata.size() == retained.lines.size() &&
        retained.discarded == 544 &&
        std::ranges::all_of(retained.lines, [](const auto& line) { return line.starts_with("[INFO] [Worker] ") && line.ends_with(" complete"); }),
        "Concurrent synchronized messages must retain bounded, complete lines with matching timestamps."
    );

    output << string(6000, 'x') << " LONG MESSAGE END\n";
    m1tmc::TerminalLogView long_view;

    auto long_page = long_view.render(24, log);

    require(
        long_page.secondary.lines.size() > 1 &&
        long_page.secondary.lines.back().contains("LONG MESSAGE END") &&
        std::ranges::all_of(long_page.secondary.lines, [](const auto& line) { return line.size() <= m1tmc::MAXIMUM_PANEL_LINE_CHARACTERS; }),
        "Messages longer than a presentation line must retain their complete tail for scrolling and Copy."
    );

    output << "[WARN] [Capture] Buffered output\n[ERROR] [Capture] Disk full\n[ERROR] [Agent] Key missing\n";
    m1tmc::TerminalLogView view;
    view.set_severity('2');
    view.set_filter("CAPTURE");

    auto page = view.render(24, log);

    require(
        page.primary.lines.size() == 2 &&
        page.secondary.lines.front().contains("Disk full") &&
        view.copy_selection().contains("UTC [ERROR] [Capture]"),
        "Severity and case-insensitive category search must combine, preserving exact selected message copying."
    );

    view.navigate(-1, log);
    output << "[ERROR] [Capture] Later failure\n";

    require(view.render(24, log).secondary.lines.front().contains("Buffered output"), "Filtering and inspection must remain stable while paused.");

    view.toggle_pause(log);
    view.set_severity('3');

    require(view.render(24, log).primary.lines.size() == 2, "Resuming an error-filtered view must include matching new errors.");

    view.set_filter("missing-value");
    page = view.render(24, log);

    require(
        !page.primary.selectable &&
        page.primary.lines.front().contains("No retained messages match") &&
        view.copy_selection().empty(),
        "A filtered empty log must not copy a stale selection."
    );
    require(m1tmc::tui_timestamp(1001000) == "1970-01-01 00:00:01.001 UTC", "Diagnostic timestamps must use a consistent UTC representation.");
}

void test_log_view() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    m1tmc::TerminalLogView empty_view;

    const auto empty = render_test_page(empty_view.render(24, log), 80, 24);

    require(
        m1tmc::test::contains_line(empty, "No application output retained yet.") &&
        m1tmc::test::contains_line(empty, "Application output (all connections)"),
        "Empty logs must explain their state and application-wide scope."
    );

    for (int index = 0; index < 300; ++index) {
        output << "Line " << index << '\n';
    }
    output << string(9000, 'x') << '\n';

    const auto snapshot = log.snapshot();

    require(
        snapshot.lines.size() == 256 &&
        snapshot.discarded == 45 &&
        snapshot.truncated == 1 &&
        snapshot.lines.back().size() == m1tmc::MAXIMUM_LOG_LINE_CHARACTERS,
        "Log retention must bound both line count and line length."
    );

    m1tmc::TerminalLogView view;
    view.reset();
    view.navigate(-20, log);

    const auto paused_page = view.render(24, log);
    const auto frozen = render_test_page(paused_page, 120, 24);

    require(paused_page.primary.paused, "Paused logs must use the shared snapshot accent.");

    require(std::ranges::any_of(paused_page.actions, [](const auto& action) { return action.label == "Space Resume live" && action.enabled; }), "Paused logs must offer a visible action to resume live output.");

    output << "NEW LOG LINE\n";

    require(render_test_page(view.render(24, log), 120, 24) == frozen, "Scrolled log views must remain stable while logging continues.");

    view.toggle_pause(log);

    require(!view.render(24, log).primary.paused, "Resumed logs must restore their normal accent.");

    const auto live = render_test_page(view.render(24, log), 120, 24);
    string all;

    for (const auto& line : live) {
        all += line;
    }

    require(all.find("NEW LOG LINE") != string::npos && all.find("live tail") != string::npos, "Resuming logs must return to the latest lines.");
}

void test_log_selection_and_severity() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    output << "[INFO] Listener started\n[WARN] Capture is buffered\n[ERROR] Capture failed\n";
    output << "A packet contains the text ERROR: without declaring a log level\n";

    const auto long_line = string(400, 'x') + " END OF OUTPUT";
    output << long_line << '\n';
    m1tmc::TerminalLogView view;

    auto page = view.render(24, log, 120);

    require(
        page.primary.selectable &&
        page.primary.selected == 4 &&
        page.secondary.lines.front() == long_line,
        "Live logs must select the latest retained line and preserve its complete text in details."
    );
    require(
        page.primary.styles[0].front().tone == m1tmc::TuiTone::Field &&
        page.primary.styles[1].front().tone == m1tmc::TuiTone::Modified &&
        page.primary.styles[2].front().tone == m1tmc::TuiTone::Error &&
        page.primary.styles[3].front().tone == m1tmc::TuiTone::Data,
        "Severity must follow explicit prefixes rather than words inside unclassified application output."
    );

    for (const auto columns : {80, 120, 160}) {
        m1tmc::TuiPageAreas areas;
        m1tmc::render_tui_page(view.render(24, log, columns), columns - 1, 24, &areas);

        require(areas.primary.visible_rows > 0 && areas.secondary.visible_rows > 0, "Logs must retain both selectable rows and readable details at supported widths.");
    }

    view.navigate(-2, log);
    page = view.render(24, log, 120);

    for (int index = 0; index < 300; ++index) {
        output << "New line " << index << '\n';
    }

    const auto paused = view.render(24, log, 120);

    require(paused.primary.selected == page.primary.selected && paused.secondary.lines == page.secondary.lines, "Selection and complete details must survive new output and live-buffer eviction while paused.");

    view.toggle_pause(log);

    require(view.render(24, log, 120).secondary.lines.front() == "New line 299", "Resuming must select the latest output.");
}

}
