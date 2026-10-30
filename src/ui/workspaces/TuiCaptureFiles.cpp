// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiCaptureFiles.hpp"

#include "ui/workspaces/CaptureBrowser.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>

#include <chrono>
#include <exception>
#include <utility>

namespace m1tmc {

using ftxui::Event;
using ftxui::flex;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::vbox;
using ftxui::Dimension::Fixed;
using std::make_unique;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::chrono::milliseconds;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_CAPTURE_PATH_BYTES = 4096;

}

TuiCaptureFiles::TuiCaptureFiles(CaptureInspectionOptions options, bool home)
    : initial_options(move(options)), home(home), action_bar([this](unsigned char value) { key(value); }) {
    root = Renderer(action_bar.component(), [this] {
        const size_t reserved = action_bar.rows(render_columns) + 1;
        return vbox({tui_page_body(displayed, render_columns, render_rows > reserved ? render_rows - reserved : 1) | flex, separator(),
            action_bar.render(render_columns)});
    });
    if (!initial_options.path.empty()) {
        start_load(initial_options.path, false);
    }
}

TuiCaptureFiles::~TuiCaptureFiles() {
    cancellation.request_stop();
}

bool TuiCaptureFiles::busy() const {
    return loading.valid();
}

bool TuiCaptureFiles::closed() const {
    return close_requested;
}

int TuiCaptureFiles::exit_status() const {
    if (!index) {
        return failed ? 1 : 0;
    }
    const bool incomplete = index->stats().invalid || index->stats().io_error || index->limited();
    return incomplete ? 2 : 0;
}

void TuiCaptureFiles::cancel_loading() {
    if (busy()) {
        cancelled = true;
        cancellation.request_stop();
    }
}

void TuiCaptureFiles::open(path suggestion) {
    cancel_loading();
    close_requested = false;
    editing = true;
    input = index ? index->file_path().string() : suggestion.string();
    text.reset();
    message.clear();
}

void TuiCaptureFiles::start_load(path file, bool reload_requested) {
    if (busy()) {
        return;
    }
    pending_path = move(file);
    if (!reload_requested) {
        input = pending_path.string();
    }
    cancellation = {};
    cancelled = false;
    reloading = reload_requested;
    editing = false;
    message.clear();
    const auto token = cancellation.get_token();
    try {
        loading = std::async(std::launch::async, [file = pending_path, token]() -> LoadResult {
            auto loaded = make_unique<CaptureIndex>(file);
            const auto result = loaded->open(token);
            if (!result) {
                return std::unexpected(result.error());
            }
            return loaded;
        });
    } catch (const std::exception& error) {
        failed = true;
        editing = !reloading || !browser;
        message = "Could not begin capture indexing: " + string(error.what());
    }
}

void TuiCaptureFiles::reload() {
    if (index) {
        start_load(index->file_path(), true);
    }
}

void TuiCaptureFiles::refresh() {
    if (!busy() || loading.wait_for(milliseconds(0)) != std::future_status::ready) {
        return;
    }
    try {
        auto result = loading.get();
        if (cancelled) {
            message = browser ? "Indexing cancelled. The previous capture is unchanged." : "Indexing cancelled. Choose a capture file to try again.";
            return;
        }
        if (!result) {
            message = result.error();
            failed = true;
            editing = !reloading || !browser;
            return;
        }
        const bool use_initial = !index && pending_path == initial_options.path;
        auto next_index = move(*result);
        auto options = use_initial ? initial_options : CaptureInspectionOptions{};
        options.path = next_index->file_path();
        auto next_browser = make_unique<CaptureBrowser>(*next_index, move(options), CaptureFileAccess{[this] { open(); }, [this] { reload(); }, home});
        browser = move(next_browser);
        index = move(next_index);
        editing = false;
        failed = false;
        message.clear();
    } catch (const std::exception& error) {
        failed = true;
        editing = !reloading || !browser;
        message = "Could not open capture: " + string(error.what());
    }
}

void TuiCaptureFiles::back() {
    refresh();
    if (busy()) {
        cancel_loading();
        editing = !browser;
        message = "Cancelling capture indexing...";
    } else if (editing) {
        editing = false;
        close_requested = !browser;
        message.clear();
    } else if (browser) {
        if (!message.empty()) {
            message.clear();
        } else {
            browser->back();
        }
    } else {
        close_requested = true;
    }
}

void TuiCaptureFiles::paste(unsigned char value) {
    if (editing && !busy()) {
        text.append(input, value, MAXIMUM_CAPTURE_PATH_BYTES);
        if (text.failed()) {
            message = text.error();
        }
    } else if (!busy() && browser) {
        browser->paste(value);
    }
}

bool TuiCaptureFiles::key(unsigned char value) {
    refresh();
    if (value == TERMINAL_KEY_QUIT) {
        cancel_loading();
        close_requested = true;
    } else if (value == TERMINAL_KEY_ESCAPE) {
        back();
    } else if (editing && !busy()) {
        if (value == '\r' || value == '\n') {
            if (!text.ready()) {
                message = text.error();
            } else if (input.empty()) {
                message = "Enter the path of a m1tmc JSONL capture file.";
            } else {
                start_load(path(input), false);
            }
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            text.reset();
            message.clear();
        } else if (value == TERMINAL_KEY_BACKSPACE || value == TERMINAL_KEY_DELETE) {
            text.backspace(input);
        } else {
            paste(value);
        }
    } else if (value == 'q' && busy()) {
        cancel_loading();
        close_requested = true;
    } else if (!busy() && browser) {
        close_requested = browser->key(value);
    }
    return close_requested;
}

void TuiCaptureFiles::escape(string_view sequence) {
    if (editing || busy() || !message.empty()) {
        const auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows);
        if (mouse) {
            root->OnEvent(Event::Mouse(string(sequence), *mouse));
        }
    } else if (browser) {
        browser->view().escape(sequence);
    }
}

string TuiCaptureFiles::render(size_t columns, size_t rows) {
    refresh();
    if (browser && !editing && !busy()) {
        auto frame = browser->render(columns, rows);
        if (message.empty()) {
            return frame;
        }
        TuiPage error;
        error.title = failed ? "Capture reload failed | previous snapshot preserved" : "Capture loading cancelled | previous snapshot preserved";
        error.primary.title = "Read error";
        error.primary.lines = {message, "Esc returns to the previous snapshot. O opens another file; r retries reload."};
        error.actions = {{"Esc Previous snapshot", TERMINAL_KEY_ESCAPE}, {"O Open capture", 'O'}, {"r Retry reload", 'r'}};
        return render_page(move(error), columns, rows);
    }
    TuiPage page;
    page.title = busy() ? "Indexing capture | READ ONLY | Esc cancels" : "Open capture | READ ONLY";
    page.primary.title = busy() ? "Reading JSONL records" : "Choose a capture file";
    page.primary.lines = {"Opening captures does not start or stop the proxy, connect to a server, or send packets.",
        busy() ? pending_path.string() : "Paste a full or relative path. Spaces and UTF-8 names are supported.",
        "Empty files and skipped invalid records are reported. Original files are never written."};
    page.message = message;
    page.shortcuts = {home ? "F10 Home | Ctrl+D quits application" : "Esc cancel/back | Ctrl+D quits"};
    if (busy()) {
        page.actions = {{"Esc Cancel indexing", TERMINAL_KEY_ESCAPE}};
    } else {
        const string label = "Capture path: ";
        page.prompt = label + tui_text_tail(input, columns > label.size() ? columns - label.size() - 1 : 0);
        page.actions = {{"Enter Open capture", '\r'}, {browser ? "Esc Previous capture" : "Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    return render_page(move(page), columns, rows);
}

string TuiCaptureFiles::render_page(TuiPage page, size_t columns, size_t rows) {
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        render_columns = 0;
        render_rows = 0;
        return "Capture view needs at least 80x24. Resize or press Esc to go back.";
    }
    render_columns = std::min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    render_rows = std::min(rows, MAXIMUM_TERMINAL_ROWS);
    displayed = move(page);
    action_bar.set(displayed.actions);
    auto screen = Screen::Create(Fixed(static_cast<int>(render_columns)), Fixed(static_cast<int>(render_rows)));
    Render(screen, root->Render());
    return screen.ToString();
}

TerminalView TuiCaptureFiles::view() {
    return {[this](unsigned char value) { return key(value); }, [this](unsigned char value) { paste(value); }, [this] { back(); },
        [this](int amount) {
            if (browser && !editing && !busy()) {
                browser->navigate(amount);
            }
        },
        [this](size_t columns, size_t rows) { return render(columns, rows); }, [this](string_view sequence) { escape(sequence); }, [this] { return closed(); }};
}

}
