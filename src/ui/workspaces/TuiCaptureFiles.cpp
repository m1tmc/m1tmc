// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiCaptureFiles.hpp"

#include "ui/localization/Localization.hpp"

#include "ui/workspaces/CaptureBrowser.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>

#include <chrono>
#include <algorithm>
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
using std::size_t;
using std::string;
using std::string_view;
using std::chrono::milliseconds;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_CAPTURE_PATH_BYTES = 4096;
constexpr size_t MAXIMUM_CAPTURE_DIRECTORY_ENTRIES = 4096;
constexpr size_t MAXIMUM_CAPTURE_FILES = 128;

}

TuiCaptureFiles::TuiCaptureFiles(CaptureInspectionOptions options, bool home)
    : initial_options(std::move(options)), home(home), action_bar([this](unsigned char value) { key(value); }) {
    root = Renderer(action_bar.component(), [this] {
        const size_t reserved = action_bar.rows(render_columns) + 1;

        return vbox({
            tui_page_body(displayed, render_columns, render_rows > reserved ? render_rows - reserved : 1, &areas) | flex,
            separator(),
            action_bar.render(render_columns)
        });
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

    const bool incomplete = index->stats().invalid ||
        index->stats().io_error || index->limited();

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
    choosing = true;
    editing = false;
    input = index ? index->file_path().string() : suggestion.string();
    text_input.reset();
    path_cursor = input.size();
    message.clear();

    auto folder = index ? index->file_path().parent_path() : suggestion.parent_path();

    if (folder.empty()) {
        folder = std::filesystem::current_path();
    }

    list_files(std::move(folder));
}

void TuiCaptureFiles::list_files(path folder) {
    directory = std::move(folder);
    files.clear();
    selected = 0;

    std::error_code error;
    auto absolute = std::filesystem::absolute(directory, error);

    if (!error) {
        directory = absolute.lexically_normal();
    }

    const auto parent = directory.parent_path();

    if (!parent.empty() && parent != directory) {
        files.push_back(parent);
    }

    std::filesystem::directory_iterator entry(directory, error);
    const std::filesystem::directory_iterator end;
    size_t scanned = 0;

    for (; !error && entry != end; entry.increment(error)) {
        if (++scanned > MAXIMUM_CAPTURE_DIRECTORY_ENTRIES || files.size() >= MAXIMUM_CAPTURE_FILES) {
            message = community_messages().text("tui.capturefiles.file_list_limit_reached_enter_a_path_to_open");
            break;
        }

        const auto status = entry->status(error);

        if (
            !error &&
            (std::filesystem::is_directory(status) || (std::filesystem::is_regular_file(status) && entry->path().extension() == ".jsonl"))
        ) {
            files.push_back(entry->path());
        }
    }

    if (error) {
        message = community_messages().text("tui.capturefiles.cannot_browse_this_folder_enter_a_capture_path", {{"error_message", error.message()}});
    }

    const size_t first = !files.empty() && files.front() == parent ? 1 : 0;
    std::sort(files.begin() + first, files.end());
    const auto suggested_path = input.empty() ? path{} : std::filesystem::absolute(path(input), error).lexically_normal();
    const auto suggested = std::find(files.begin(), files.end(), suggested_path);

    if (suggested != files.end()) {
        selected = static_cast<size_t>(suggested - files.begin());
    } else {
        const auto capture = std::ranges::find_if(files, [](const auto& file) { return file.extension() == ".jsonl"; });

        if (capture != files.end()) {
            selected = static_cast<size_t>(capture - files.begin());
        }
    }
}

void TuiCaptureFiles::navigate_files(int amount) {
    if (!files.empty()) {
        selected = static_cast<size_t>(std::clamp(static_cast<long long>(selected) + amount, 0LL, static_cast<long long>(files.size() - 1)));
    }
}

void TuiCaptureFiles::start_load(path file, bool reload_requested) {
    if (busy()) {
        return;
    }

    pending_path = std::move(file);

    if (!reload_requested) {
        input = pending_path.string();
        path_cursor = input.size();
    }

    cancellation = {};
    cancelled = false;
    reloading = reload_requested;
    editing = false;
    choosing = false;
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
        choosing = editing;
        message = community_messages().text("tui.capturefiles.could_not_begin_capture_indexing", {{"error_what", string(error.what())}});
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
            if (!browser) {
                choosing = true;
                editing = true;
            }

            message = browser ? community_messages().text("tui.capturefiles.indexing_cancelled_the_previous_capture_is_unchanged") : community_messages().text("tui.capturefiles.indexing_cancelled_choose_a_capture_file_to_try_again");

            return;
        }

        if (!result) {
            message = result.error();
            failed = true;
            editing = !reloading || !browser;
            choosing = editing;

            return;
        }

        const bool use_initial = !index && pending_path == initial_options.path;
        auto next_index = std::move(*result);
        auto options = use_initial ? initial_options : CaptureInspectionOptions{};
        options.path = next_index->file_path();

        CaptureFileAccess file_access;
        file_access.open = [this] { open(); };
        file_access.reload = [this] { reload(); };
        file_access.home = home;
        auto next_browser = make_unique<CaptureBrowser>(*next_index, std::move(options), std::move(file_access));

        browser = std::move(next_browser);
        index = std::move(next_index);
        editing = false;
        choosing = false;
        failed = false;
        message.clear();
    } catch (const std::exception& error) {
        failed = true;
        editing = !reloading || !browser;
        choosing = editing;
        message = community_messages().text("tui.capturefiles.could_not_open_capture", {{"error_what", string(error.what())}});
    }
}

void TuiCaptureFiles::back() {
    refresh();

    if (busy()) {
        cancel_loading();
        editing = !browser;
        choosing = !browser;
        message = community_messages().text("tui.capturefiles.cancelling_capture_indexing");
    } else if (choosing) {
        editing = false;
        choosing = false;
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
    if (choosing && editing && !busy()) {
        text_input.insert(input, path_cursor, value, MAXIMUM_CAPTURE_PATH_BYTES);

        if (text_input.failed()) {
            message = text_input.error();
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
    } else if (choosing && !busy() && !editing) {
        if (value == 'p' || value == TERMINAL_KEY_CLEAR) {
            editing = true;
            text_input.reset();

            if (value == TERMINAL_KEY_CLEAR) {
                input.clear();
            }

            path_cursor = input.size();
        } else if ((value == '\r' || value == '\n') && selected < files.size()) {
            std::error_code error;

            if (std::filesystem::is_directory(files[selected], error)) {
                list_files(files[selected]);
            } else {
                start_load(files[selected], false);
            }
        } else if (value == 'r') {
            list_files(directory);
        } else if (value == 'j' || value == 'k') {
            navigate_files(value == 'j' ? 1 : -1);
        } else if (value == 'q') {
            close_requested = true;
        }
    } else if (choosing && editing && !busy()) {
        if (value == TERMINAL_KEY_FILTERS) {
            editing = false;
            const path suggested(input);
            std::error_code error;
            path folder = suggested;

            if (!std::filesystem::is_directory(suggested, error)) {
                const auto parent = suggested.parent_path();
                folder = parent.empty() ? directory : parent;
            }

            list_files(std::move(folder));
        } else if (value == '\r' || value == '\n') {
            if (!text_input.ready()) {
                message = text_input.error();
            } else if (input.empty()) {
                message = community_messages().text("tui.capturefiles.enter_the_path_of_a_m1tmc_jsonl_capture_file");
            } else {
                start_load(path(input), false);
            }
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            path_cursor = 0;
            text_input.reset();
            message.clear();
        } else if (value == TERMINAL_KEY_BACKSPACE || value == TERMINAL_KEY_DELETE) {
            text_input.backspace(input, path_cursor);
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
    if (choosing && editing && !busy() && tui_edit_text(input, path_cursor, sequence)) {
        return;
    }

    if (choosing || busy() || !message.empty()) {
        if (choosing && !editing && !busy()) {
            if (const auto step = terminal_vertical_step(sequence)) {
                navigate_files(*step);

                return;
            }
        }

        const auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows);

        if (mouse) {
            if (choosing && !editing && !busy()) {
                if (
                    const auto row = areas.primary.row_at(mouse->x, mouse->y); row &&
                    mouse->button == ftxui::Mouse::Left &&
                    mouse->motion == ftxui::Mouse::Pressed
                ) {
                    selected = *row;

                    return;
                }

                if (mouse->button == ftxui::Mouse::WheelUp || mouse->button == ftxui::Mouse::WheelDown) {
                    navigate_files(mouse->button == ftxui::Mouse::WheelUp ? -1 : 1);

                    return;
                }
            }

            root->OnEvent(Event::Mouse(string(sequence), *mouse));
        }
    } else if (browser) {
        browser->view().escape(sequence);
    }
}

string TuiCaptureFiles::render(size_t columns, size_t rows) {
    refresh();

    if (browser && !choosing && !busy()) {
        auto frame = browser->render(columns, rows);

        if (message.empty()) {
            return frame;
        }

        TuiPage error;
        error.title = failed ? community_messages().text("tui.capturefiles.capture_reload_failed_previous_snapshot_preserved") : community_messages().text("tui.capturefiles.capture_loading_cancelled_previous_snapshot_preserved");
        error.primary.title = community_messages().text("tui.capturefiles.read_error");
        error.primary.lines = {message, community_messages().text("tui.capturefiles.esc_returns_to_the_previous_snapshot_o_opens_another")};
        error.actions = {{community_messages().text("tui.capturefiles.esc_previous_snapshot"), TERMINAL_KEY_ESCAPE}, {community_messages().text("tui.capturebrowser.o_open_capture"), 'O'}, {community_messages().text("tui.capturefiles.r_retry_reload"), 'r'}};

        return render_page(std::move(error), columns, rows);
    }

    TuiPage page;
    page.title = busy() ? community_messages().text("tui.capturefiles.indexing_capture_read_only_esc_cancels") : community_messages().text("tui.capturefiles.open_capture_read_only");
    page.primary.title = busy() ? community_messages().text("tui.capturefiles.reading_jsonl_records") : community_messages().text("tui.capturefiles.choose_a_capture_file");

    if (choosing && !editing && !busy()) {
        page.primary.title = community_messages().text("tui.capturefiles.saved_captures_and_folders");
        page.primary.wrap = false;
        page.primary.selectable = !files.empty();
        page.primary.selected = selected;
        page.status = {community_messages().text("tui.capturefiles.folder", {{"directory_string", directory.string()}}), community_messages().text("tui.capturefiles.opening_a_capture_is_read_only_and_does_not")};

        for (const auto& file : files) {
            std::error_code error;
            const bool folder = std::filesystem::is_directory(file, error);
            page.primary.lines.push_back((folder ? community_messages().text("tui.capturefiles.folder_2") : "") + (file == directory.parent_path() ? ".." : file.filename().string()));
        }

        if (files.empty()) {
            page.primary.lines = {community_messages().text("tui.capturefiles.no_jsonl_captures_here_enter_a_path_to_open")};
        }
    } else {
        page.primary.lines = {
            busy() ? pending_path.string() : community_messages().text("tui.capturefiles.enter_a_full_or_relative_capture_path_spaces_and"),
            community_messages().text("tui.capturefiles.capture_files_are_opened_read_only_metadata_only_records")
        };
    }

    page.message = message;
    page.shortcuts = {home ? community_messages().text("tui.capturefiles.f10_home_ctrl_d_quits_application") : community_messages().text("tui.capturefiles.esc_cancel_back_ctrl_d_quits")};

    if (busy()) {
        page.actions = {{community_messages().text("tui.capturefiles.esc_cancel_indexing"), TERMINAL_KEY_ESCAPE}};
    } else if (!editing) {
        page.actions = {
            {community_messages().text("tui.capturefiles.enter_open_selected"), '\r', !files.empty()},
            {community_messages().text("tui.capturefiles.p_enter_path"), 'p'},
            {community_messages().text("tui.capturefiles.r_refresh_files"), 'r'},
            {browser ? community_messages().text("tui.capturefiles.esc_previous_capture") : community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}
        };
    } else {
        const string label = community_messages().text("tui.capturefiles.capture_path");
        page.prompt = label + tui_text_tail(input.substr(0, path_cursor) + '_' + input.substr(path_cursor), columns > label.size() ? columns - label.size() - 1 : 0);
        page.actions = {
            {community_messages().text("tui.capturefiles.enter_open_capture"), '\r'},
            {community_messages().text("tui.capturefiles.ctrl_f_browse_files"), TERMINAL_KEY_FILTERS},
            {browser ? community_messages().text("tui.capturefiles.esc_previous_capture") : community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}
        };
    }

    return render_page(std::move(page), columns, rows);
}

string TuiCaptureFiles::render_page(TuiPage page, size_t columns, size_t rows) {
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        render_columns = 0;
        render_rows = 0;

        return community_messages().text("tui.capturefiles.capture_view_needs_at_least_80x24_resize_or_press");
    }

    render_columns = std::min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    render_rows = std::min(rows, MAXIMUM_TERMINAL_ROWS);
    displayed = std::move(page);
    action_bar.set(displayed.actions);
    auto screen = Screen::Create(Fixed(static_cast<int>(render_columns)), Fixed(static_cast<int>(render_rows)));
    Render(screen, root->Render());

    return screen.ToString();
}

TerminalView TuiCaptureFiles::view() {
    TerminalView view;
    view.key = [this](unsigned char value) { return key(value); };
    view.paste = [this](unsigned char value) { paste(value); };
    view.back = [this] { back(); };
    view.navigate = [this](int amount) {
        if (choosing && !editing && !busy()) {
            navigate_files(amount);
        } else if (browser && !choosing && !busy()) {
            browser->navigate(amount);
        }
    };
    view.render = [this](size_t columns, size_t rows) { return render(columns, rows); };
    view.escape = [this](string_view sequence) { escape(sequence); };
    view.closed = [this] { return closed(); };

    return view;
}

}
