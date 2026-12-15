// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/workspaces/TuiConnection.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

using m1tmc::TuiCaptureFiles;
using m1tmc::test::require;
using m1tmc::test::screen_lines;
using std::size_t;
using std::string;
using std::string_view;
using std::filesystem::path;

namespace {

using m1tmc::test::type_keys;

struct Directory {
    path root;

    Directory() {
        root = m1tmc::test::temporary_directory("m1t-");
    }

    ~Directory() {
        std::filesystem::remove_all(root);
    }
};

string record(unsigned int sequence = 1, unsigned int id = 52) {
    const nlohmann::json value{
        {"schema_version", 3},
        {"payload_mode", "full"},
        {"event", "play_packet_processed"},
        {"session_id", "first"},
        {"sequence", sequence},
        {"timestamp_unix_us", 100},
        {"elapsed_us", 10},
        {"dropped_events_before", 0},
        {"protocol", 772},
        {"state", "play"},
        {"direction", "client_to_server"},
        {"processing_status", "ok"},
        {"transform", {{"action", "pass"}, {"rules", nlohmann::json::array()}}},
        {"original", {{"id", id}, {"payload_size", 2}, {"payload_hex", "0005"}}},
        {"result", {{"ref", "original"}}}
    };
    return value.dump() + '\n';
}

bool contains(const string& frame, string_view text) {
    const auto lines = screen_lines(frame);

    return m1tmc::test::contains_line(lines, text);
}

void settle(TuiCaptureFiles& files) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (files.busy() && std::chrono::steady_clock::now() < deadline) {
        files.refresh();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    require(!files.busy(), "Capture indexing must finish or acknowledge cancellation without blocking the UI.");
}

void open(TuiCaptureFiles& files, const path& file) {
    files.open();
    files.key(21);
    type_keys(files, file.string());
    files.key('\r');
    settle(files);
}

void test_open_failures_preserve_the_previous_capture() {
    Directory directory;
    const auto capture = directory.root / "capture é sample.jsonl";
    std::ofstream(capture) << record();

    TuiCaptureFiles files;
    open(files, capture);

    require(contains(files.render(120, 40), "OFFLINE CAPTURE") && contains(files.render(120, 40), "capture é sample.jsonl"), "Capture paths with spaces and UTF-8 must open in the shared read-only browser.");

    files.key('b');

    const auto pinned = files.render(120, 40);

    require(contains(pinned, "baseline L1"), "An opening test must retain a known baseline.");

    open(files, directory.root / "missing.jsonl");

    require(contains(files.render(120, 40), "not found") && !files.closed(), "Missing paths must leave an editable prompt, not terminate browsing.");

    files.back();

    require(contains(files.render(120, 40), "baseline L1"), "Cancelling a failed open must preserve the previous capture and baseline.");

    open(files, directory.root);

    require(contains(files.render(120, 40), "is a directory"), "Directory mistakes must explain that a JSONL file is required.");

    files.back();
}

void test_reload_resets_selection_and_preserves_a_failed_snapshot() {
    Directory directory;
    const auto capture = directory.root / "capture.jsonl";
    std::ofstream(capture) << record();

    TuiCaptureFiles files;
    open(files, capture);
    files.key('b');
    std::ofstream(capture, std::ios::app) << record(2);
    files.key('r');
    settle(files);

    auto frame = files.render(120, 40);

    require(contains(frame, "Matches 2 | Records 2") && !contains(frame, "baseline L1"), "Reload must index appended data and clear old selection/baseline state.");

    files.key('/');
    type_keys(files, "q");

    require(!files.closed() && contains(files.render(120, 40), "Name contains: q"), "The close shortcut must remain ordinary text inside a browser filter.");

    files.back();

    const auto moved = directory.root / "moved.jsonl";
    std::filesystem::rename(capture, moved);
    files.key('r');
    settle(files);

    require(contains(files.render(120, 40), "previous snapshot preserved"), "A failed reload must retain its old index and explain recovery.");

    files.back();

    require(contains(files.render(120, 40), "Matches 2 | Records 2"), "Escape after a reload failure must restore the old snapshot.");
}

void test_empty_and_invalid_captures_report_actionable_diagnostics() {
    Directory directory;
    TuiCaptureFiles files;
    const auto empty = directory.root / "empty.jsonl";
    std::ofstream(empty).close();
    open(files, empty);

    require(contains(files.render(120, 40), "This capture file is empty."), "Empty files must be distinguished from restrictive display filters.");

    std::ofstream(empty) << "not json\n";
    files.key('r');
    settle(files);

    const auto frame = files.render(120, 40);

    require(contains(frame, "Invalid 1") && contains(frame, "No supported capture records"), "A file with only invalid records must offer diagnostics rather than claim that filters hid valid data.");

    files.key('?');

    require(contains(files.render(180, 70), "Line 1:"), "Skipped records must retain actionable line diagnostics.");
    require(files.exit_status() == 2, "An incomplete or invalid capture must retain the CLI's diagnostic exit status.");
}

void test_cancel_and_initial_filters() {
    Directory directory;
    const auto capture = directory.root / "capture.jsonl";
    const auto data = record() + record(2, 53);
    std::ofstream(capture) << data;
    m1tmc::CaptureInspectionOptions options;
    options.path = capture;
    options.identifier = 53;

    TuiCaptureFiles files(options);
    settle(files);

    require(contains(files.render(120, 40), "Matches 1"), "The first CLI open must preserve supplied filters.");

    files.key('r');
    settle(files);

    require(contains(files.render(120, 40), "Matches 2"), "Explicit reload must reset stale file-specific filters.");

    files.key('b');
    files.open();
    files.key(21);
    type_keys(files, capture.string());
    files.key('\r');

    require(files.busy(), "Indexing must run asynchronously from terminal input handling.");

    files.cancel_loading();
    settle(files);
    files.back();

    require(contains(files.render(120, 40), "baseline L1"), "Cancelling must not install an already-completed or partial replacement over the previous capture.");

    files.open();
    files.key(21);
    type_keys(files, string(4097, 'x'));
    files.key('\r');

    require(!files.busy() && contains(files.render(120, 40), "Input exceeds"), "Oversized paths must not launch indexing of silently truncated names.");

    files.key(21);

    m1tmc::test::paste_text(files, string("q\r\n\x1b[21~"));

    require(!files.busy() && !files.closed(), "Pasted controls must not open files, close the view, or activate Home.");

    files.back();
    files.key('q');

    require(files.closed(), "Closing a capture view must be explicit outside active input.");

    std::ifstream input(capture);

    require(string(std::istreambuf_iterator<char>(input), {}) == data, "Capture browsing, cancellation and recovery must never write the source file.");

    std::stop_source cancellation;
    std::istringstream stream(data);

    const auto stats = m1tmc::scan_capture(stream, [&](const auto&, const auto&) { cancellation.request_stop(); }, [](auto, auto) {}, cancellation.get_token());

    require(stats.cancelled && stats.records == 1, "The scanner must acknowledge cancellation between records without reporting partial bytes as a corrupt record.");
}

void test_home_open_has_no_proxy_side_effects() {
    Directory directory;
    const auto capture = directory.root / "offline.jsonl";
    std::ofstream(capture) << record();

    size_t starts = 0;
    size_t stops = 0;
    m1tmc::ProxyConnectionSnapshot snapshot;
    m1tmc::ProxyConnectionAccess access;
    access.snapshot = [&] {
        return snapshot;
    };
    access.start = [&](const auto&) -> std::expected<void, string> {
        ++starts;

        return {};
    };
    access.stop = [&] {
        ++stops;
    };
    access.save = [](const auto&) -> std::expected<void, string> {
        return {};
    };
    m1tmc::TuiConnection connection(access);

    auto frame = connection.render(119, 40);

    connection.escape(m1tmc::test::mouse_at(frame, "Open capture", 0));

    require(contains(connection.render(119, 40), "Saved captures and folders"), "Home must offer capture browsing without starting a connection.");

    connection.key('p');
    connection.key(21);

    m1tmc::test::paste_text(connection, capture.string());

    connection.key('\r');

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        connection.refresh();
        frame = connection.render(119, 40);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (!contains(frame, "OFFLINE CAPTURE") && std::chrono::steady_clock::now() < deadline);

    require(
        contains(frame, "OFFLINE CAPTURE") &&
        !starts &&
        !stops &&
        !connection.workspace_visible(),
        "Opening a capture must use the offline view without starting networking or enabling live Workbench."
    );

    connection.key('q');

    require(!connection.quit_requested() && contains(connection.render(119, 40), "Open capture"), "q in an embedded capture must return to Home and leave the application available.");

    snapshot.state = m1tmc::ProxyConnectionState::Listening;
    connection.refresh();
    frame = connection.render(119, 40);
    connection.escape(m1tmc::test::mouse_at(frame, "Open capture", 0));
    connection.home();

    require(
        !starts &&
        !stops &&
        !connection.quit_requested(),
        "Leaving a capture must not stop an already-running proxy."
    );
}

}

int main() {
    return m1tmc::test::run([&] {
        test_open_failures_preserve_the_previous_capture();
        test_reload_resets_selection_and_preserves_a_failed_snapshot();
        test_empty_and_invalid_captures_report_actionable_diagnostics();
        test_cancel_and_initial_filters();
        test_home_open_has_no_proxy_side_effects();
        std::cout << "Capture opening tests passed.\n";
        return 0;
    });
}
