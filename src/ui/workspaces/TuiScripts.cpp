// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiScripts.hpp"

#include "control/ExperimentScript.hpp"
#include "platform/Files.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <cstdlib>
#include <charconv>
#include <expected>
#include <fstream>
#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SCRIPT_NAME_CHARACTERS = 64;
constexpr size_t MAXIMUM_SAVED_SCRIPTS = 128;
constexpr size_t MAXIMUM_SCRIPT_DIRECTORY_ENTRIES = 4096;

bool valid_name(string_view name) {
    if (name.empty() || name.size() > MAXIMUM_SCRIPT_NAME_CHARACTERS) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](unsigned char value) {
        const bool lower = value >= 'a' && value <= 'z';
        const bool upper = value >= 'A' && value <= 'Z';
        const bool digit = value >= '0' && value <= '9';
        return lower || upper || digit || value == '_' || value == '-';
    });
}

expected<string, string> read_script(const path& file) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(file, error))) {
        return unexpected("Script must be an available regular file, not a symlink.");
    }
    std::ifstream stream(file, std::ios::binary);
    string contents(MAXIMUM_SCRIPT_BYTES + 1, '\0');
    stream.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!stream.is_open() || stream.bad() || (!stream && !stream.eof()) || stream.gcount() > static_cast<std::streamsize>(MAXIMUM_SCRIPT_BYTES)) {
        return unexpected("Cannot read script, or file exceeds 64 KiB.");
    }
    contents.resize(static_cast<size_t>(stream.gcount()));
    if (!valid_tui_utf8(contents)) {
        return unexpected("Script file contains invalid UTF-8. Buffer unchanged.");
    }
    return contents;
}

size_t diagnostic_line(string_view message) {
    if (!message.starts_with("Line ")) {
        return 0;
    }
    size_t line = 0;
    const auto parsed = std::from_chars(message.data() + 5, message.data() + message.size(), line);
    return parsed.ec == std::errc{} ? line : 0;
}

size_t line_start(string_view text, size_t cursor) {
    if (cursor == 0) {
        return 0;
    }
    const auto newline = text.rfind('\n', cursor - 1);
    return newline == string_view::npos ? 0 : newline + 1;
}

}

path default_script_directory() {
    const auto directory = configuration_directory();
    return directory.empty() ? std::filesystem::current_path() / "m1tmc-scripts" : directory / "scripts";
}

TuiScripts::TuiScripts(ScriptWorkspaceAccess access) : access(move(access)) {
}

std::optional<std::int32_t> TuiScripts::execution_protocol() const {
    const auto& script = analyze();
    return script ? std::optional<std::int32_t>(script->protocol_version) : std::nullopt;
}

void TuiScripts::refresh(optional<uint64_t> value, optional<SessionSnapshot> current) {
    session = value;
    connection = move(current);
}

void TuiScripts::open(optional<uint64_t> value) {
    refresh(value);
    visible = true;
    list();
}

bool TuiScripts::input_active() const {
    return editing || naming || discarding || removing;
}

void TuiScripts::cancel_input() {
    pending_run = false;
    removing = false;
    removing_file.clear();
    removing_contents.clear();
    if (discarding) {
        discarding = false;
        message = "Discard cancelled. Buffer retained.";
        message_error = false;
        return;
    }
    editing = false;
    naming = false;
    discarding = false;
    input.clear();
    name_input.reset();
    message_error = false;
    message = text != saved ? "Unsaved buffer retained. Save before running." : "Cancelled.";
}

void TuiScripts::close() {
    discarding = false;
    cancel_input();
    visible = false;
}

void TuiScripts::list() {
    const string previous = selected < files.size() ? files[selected] : name + ".m1t";
    files.clear();
    preview_name.clear();
    preview_text.clear();
    preview_error.clear();
    std::error_code error;
    if (access.directory.empty()) {
        message = "Script workspace unavailable.";
        return;
    }
    std::filesystem::directory_iterator entries(access.directory, error), end;
    if (error) {
        message = error == std::errc::no_such_file_or_directory ? "" : "Cannot read script directory: " + error.message();
        message_error = !message.empty();
        return;
    }
    size_t scanned = 0;
    for (; entries != end && !error; entries.increment(error)) {
        if (++scanned > MAXIMUM_SCRIPT_DIRECTORY_ENTRIES) {
            message = "Directory scan limit reached; showing retained scripts.";
            break;
        }
        const auto& entry = *entries;
        if (entry.path().extension() == ".m1t" && valid_name(entry.path().stem().string()) && std::filesystem::is_regular_file(entry.symlink_status(error))) {
            files.push_back(entry.path().filename().string());
        }
        if (files.size() == MAXIMUM_SAVED_SCRIPTS) {
            message = "Showing at most 128 saved scripts.";
            break;
        }
    }
    std::sort(files.begin(), files.end());
    const auto found = std::find(files.begin(), files.end(), previous);
    selected = found != files.end() ? static_cast<size_t>(found - files.begin()) : 0;
}

void TuiScripts::load(const string& filename) {
    if (text != saved) {
        message = "Unsaved edits: save or discard before loading another script.";
        return;
    }
    auto contents = read_script(access.directory / filename);
    if (!contents) {
        message = contents.error();
        message_error = true;
        return;
    }
    saved = move(*contents);
    text = saved;
    text_input.reset();
    name = std::filesystem::path(filename).stem().string();
    cursor = 0;
    first_column = 0;
    file_view = false;
    trace_view = false;
    message = "Loaded. Nothing executed.";
    message_error = false;
}

void TuiScripts::save() {
    message_error = true;
    if (!text_input.ready() || !name_input.ready()) {
        message = !text_input.ready() ? text_input.error() : name_input.error();
        return;
    }
    if (!valid_name(input)) {
        message = "Name: 1..64 ASCII letters, digits, underscores or hyphens; no extension.";
        return;
    }
    if (access.directory.empty()) {
        message = "Script workspace unavailable.";
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(access.directory, error);
    if (error) {
        message = "Cannot create script directory: " + error.message();
        return;
    }
    const auto destination = access.directory / (input + ".m1t");
    if (input != name && std::filesystem::exists(destination, error)) {
        message = "Name already exists; choose another name or load that script first.";
        return;
    }
    if (input == name) {
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(destination, error))) {
            message = "Saved file unavailable. Choose a new name to keep this buffer.";
            return;
        }
        std::ifstream current(destination, std::ios::binary);
        string contents(saved.size() + 1, '\0');
        if (!current.is_open()) {
            message = "Cannot check saved file. Buffer retained.";
            return;
        }
        current.read(contents.data(), static_cast<std::streamsize>(contents.size()));
        contents.resize(static_cast<size_t>(current.gcount()));
        if (current.bad() || contents != saved) {
            message = "File changed externally. Reload after discarding, or save under a new name.";
            return;
        }
    }
    const auto written = atomic_save(destination, text);
    if (!written) {
        message = written.error();
        return;
    }
    name = input;
    saved = text;
    naming = false;
    list();
    const auto found = std::find(files.begin(), files.end(), name + ".m1t");
    if (found != files.end()) {
        selected = static_cast<size_t>(found - files.begin());
    }
    message_error = false;
    message = "Saved " + name + ".m1t. Nothing executed.";
    if (pending_run) {
        pending_run = false;
        run_buffer(false);
    }
}

const expected<ExperimentScript, string>& TuiScripts::analyze() const {
    if (!analysis || analyzed_text != text) {
        analysis = parse_experiment_script(text);
        analyzed_text = text;
    }
    return *analysis;
}

bool TuiScripts::can_run(bool running) const {
    const auto& script = analyze();
    if (!script || !access.run || !script->input_types.empty() || !script->event_input.empty()) {
        return false;
    }
    if (running) {
        return false;
    }
    if (!experiment_requires_session(*script)) {
        return true;
    }
    return session && (!connection || (connection->ready && connection->encrypted && connection->inspecting &&
        connection->state == ProtocolState::Play && connection->protocol == script->protocol_version));
}

void TuiScripts::run_buffer(bool save_first) {
    message_error = true;
    if (file_view || trace_view) {
        message = "Open the script buffer before running.";
        return;
    }
    const auto& script = analyze();
    if (!script) {
        message = script.error();
        return;
    }
    const bool running = access.snapshot && access.snapshot().active();
    if (!can_run(running)) {
        message = access.snapshot && access.snapshot().active() ? "A script is already running. Stop it before starting another." :
            !script->input_types.empty() || !script->event_input.empty() ? "This script requires bound input or an observed event context." :
            "Execution requires a ready connection matching this script's protocol.";
        return;
    }
    if (save_first && (text != saved || name.empty())) {
        pending_run = true;
        input = name;
        name_cursor = input.size();
        name_input.reset();
        if (name.empty()) {
            naming = true;
        } else {
            save();
            if (!naming) {
                pending_run = false;
            }
        }
        return;
    }
    if (text != saved || name.empty()) {
        message = "Save the script, or choose Save and run.";
        return;
    }
    const auto previous = access.snapshot ? access.snapshot().run_id : 0;
    message = access.run(experiment_requires_session(*script) ? *session : 0, text);
    message_error = access.snapshot && access.snapshot().run_id == previous;
    if (!message_error) {
        submitted_text = text;
        submitted_name = name + ".m1t";
        submitted_run = access.snapshot ? access.snapshot().run_id : 0;
        editing = false;
        if (access.snapshot) {
            message.clear();
        }
    }
}

void TuiScripts::remove_selected() {
    if (!file_view || selected >= files.size()) {
        return;
    }
    if (files[selected] == name + ".m1t" && text != saved) {
        message = "Save or discard this script's unsaved edits before removing its file.";
        message_error = true;
        return;
    }
    const auto contents = read_script(access.directory / files[selected]);
    if (!contents) {
        message = contents.error();
        message_error = true;
        return;
    }
    removing_file = files[selected];
    removing_contents = *contents;
    removing = true;
}

void TuiScripts::jump_to_error() {
    const auto& script = analyze();
    size_t line = script ? 0 : diagnostic_line(script.error());
    if (!line && submitted_text == text && access.snapshot) {
        line = access.snapshot().failure_source_line;
    }
    if (!line) {
        message = "No error position in this buffer. Run errors refer to the submitted snapshot.";
        return;
    }
    cursor = tui_text_position(text, line - 1, 0);
    file_view = false;
    trace_view = false;
    editing = true;
    first_column = 0;
}

string TuiScripts::copy_selection() const {
    if (file_view && selected < files.size()) {
        return read_script(access.directory / files[selected]).value_or("");
    }
    if (trace_view && access.trace) {
        string result;
        for (const auto& line : access.trace()) {
            result += line + '\n';
        }
        return result;
    }
    return text;
}

void TuiScripts::insert(unsigned char value) {
    text_input.insert(text, cursor, value, MAXIMUM_SCRIPT_BYTES, TuiTextLines::Multiple);
    if (text_input.failed()) {
        message = text_input.error();
        message_error = true;
    }
}

void TuiScripts::paste(unsigned char value) {
    if (naming) {
        name_input.insert(input, name_cursor, value, MAXIMUM_SCRIPT_NAME_CHARACTERS);
        if (name_input.failed()) {
            message = name_input.error();
        }
    } else if (editing) {
        insert(value);
    }
}

void TuiScripts::name_key(unsigned char value) {
    if (value == '\r' || value == '\n') {
        save();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        name_input.backspace(input, name_cursor);
    } else if (value == TERMINAL_KEY_CLEAR) {
        input.clear();
        name_cursor = 0;
        name_input.reset();
    } else {
        paste(value);
    }
}

void TuiScripts::edit_key(unsigned char value) {
    if (value == TERMINAL_KEY_FINISH) {
        editing = false;
        return;
    }
    if (value == TERMINAL_KEY_CLEAR) {
        text.clear();
        text_input.reset();
        cursor = 0;
        first_column = 0;
    } else if (value == TERMINAL_KEY_RELOAD) {
        if (text != saved) {
            discarding = true;
        } else {
            text_input.reset();
        }
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        text_input.backspace(text, cursor);
    } else if (value == '\r' || value == '\n') {
        const auto newline = text_input.character(value, TuiTextLines::Multiple);
        if (newline.empty()) {
            if (text_input.failed()) {
                message = text_input.error();
                message_error = true;
            }
            return;
        }
        const auto begin = line_start(text, cursor);
        size_t end = begin;
        while (end < cursor && (text[end] == ' ' || text[end] == '\t')) {
            ++end;
        }
        const string insertion = newline + text.substr(begin, end - begin);
        if (insertion.size() > MAXIMUM_SCRIPT_BYTES - text.size()) {
            text_input.reject_overflow();
            message = text_input.error();
            message_error = true;
            return;
        }
        text.insert(cursor, insertion);
        cursor += insertion.size();
    } else {
        insert(value);
    }
}

void TuiScripts::key(unsigned char value) {
    if (removing) {
        if (value == '\r' || value == '\n') {
            const auto current = read_script(access.directory / removing_file);
            if (!current || *current != removing_contents) {
                message = "File changed or became unavailable. Cancel and select it again.";
                message_error = true;
                return;
            }
            std::error_code error;
            if (!std::filesystem::remove(access.directory / removing_file, error) || error) {
                message = "Cannot remove script: " + error.message();
                message_error = true;
                return;
            }
            if (removing_file == name + ".m1t") {
                name.clear();
                saved.clear();
            }
            removing = false;
            message = "Script file removed. Working buffer retained; nothing executed.";
            list();
        }
        return;
    }
    if (value == 7 && !naming && !discarding) {
        run_buffer(true);
        return;
    }
    if (discarding) {
        discarding = false;
        if (value == 'y' || value == 'Y') {
            text = saved;
            text_input.reset();
            cursor = 0;
            first_column = 0;
            message = "Unsaved edits discarded.";
            message_error = false;
        }
        return;
    }
    if (naming) {
        name_key(value);
        return;
    }
    if (value == TERMINAL_KEY_SAVE) {
        name_input.reset();
        input = name;
        name_cursor = input.size();
        if (name.empty()) {
            naming = true;
        } else {
            save();
        }
        return;
    }
    if (editing) {
        edit_key(value);
        return;
    }
    switch (value) {
        case 'n':
            if (text != saved) {
                message = "Save or discard unsaved edits first.";
                return;
            }
            name.clear();
            text.clear();
            text_input.reset();
            saved.clear();
            cursor = 0;
            first_column = 0;
            file_view = false;
            trace_view = false;
            editing = true;
            message.clear();
            message_error = false;
            break;
        case 'e':
            file_view = false;
            trace_view = false;
            editing = true;
            message.clear();
            message_error = false;
            break;
        case 's':
            name_input.reset();
            naming = true;
            input = name;
            name_cursor = input.size();
            break;
        case 'f':
            file_view = !file_view;
            trace_view = false;
            list();
            break;
        case 't':
            trace_view = !trace_view;
            file_view = false;
            trace_offset = 0;
            break;
        case 'd':
            discarding = true;
            break;
        case 'v':
            if (access.check) {
                message = access.check(text);
                message_error = !parse_experiment_script(text);
            }
            break;
        case 'r':
            run_buffer(false);
            break;
        case 'R':
            run_buffer(true);
            break;
        case 'l':
            if (!name.empty()) {
                load(name + ".m1t");
            }
            break;
        case 'D':
            remove_selected();
            break;
        case 'g':
            jump_to_error();
            break;
        case 'x':
            if (access.stop) {
                const bool active = access.snapshot && access.snapshot().active();
                message = access.stop();
                if (active && access.snapshot().phase == ExperimentPhase::Stopped) {
                    message.clear();
                }
            }
            break;
        case '\r':
        case '\n':
            if (file_view && !files.empty()) {
                load(files[selected]);
            }
            break;
        case 'j':
        case 'k':
            escape(value == 'j' ? "\x1b[B" : "\x1b[A");
            break;
        default:
            break;
    }
}

void TuiScripts::move_cursor_up() {
    const size_t begin = line_start(text, cursor);
    if (begin == 0) {
        return;
    }
    const auto previous = begin < 2 ? string::npos : text.rfind('\n', begin - 2);
    const size_t previous_start = previous == string::npos ? 0 : previous + 1;
    const size_t previous_length = begin - 1 - previous_start;
    const size_t column = tui_character_column(string_view(text).substr(begin), cursor - begin);
    cursor = previous_start + tui_character_at_column(string_view(text).substr(previous_start, previous_length), column);
}

void TuiScripts::move_cursor_down() {
    const auto end = text.find('\n', cursor);
    if (end == string::npos) {
        return;
    }
    const auto next = text.find('\n', end + 1);
    const size_t next_end = next == string::npos ? text.size() : next;
    const size_t next_length = next_end - end - 1;
    const size_t begin = line_start(text, cursor);
    const size_t column = tui_character_column(string_view(text).substr(begin), cursor - begin);
    cursor = end + 1 + tui_character_at_column(string_view(text).substr(end + 1, next_length), column);
}

void TuiScripts::navigate(int amount) {
    if (input_active()) {
        return;
    }
    if (file_view) {
        if (!files.empty()) {
            selected = static_cast<size_t>(std::clamp(static_cast<long long>(selected) + amount, 0LL, static_cast<long long>(files.size() - 1)));
        }
    } else if (trace_view) {
        const size_t count = access.trace ? access.trace().size() : 0;
        trace_offset = static_cast<size_t>(std::clamp(static_cast<long long>(trace_offset) - amount, 0LL, static_cast<long long>(count)));
    } else {
        while (amount < 0) {
            move_cursor_up();
            ++amount;
        }
        while (amount > 0) {
            move_cursor_down();
            --amount;
        }
    }
}

void TuiScripts::escape(string_view sequence) {
    if (naming) {
        tui_edit_line(input, name_cursor, sequence);
        return;
    }
    if (discarding || removing) {
        return;
    }
    const bool up = sequence == "\x1b[A" || sequence == "\x1bOA";
    const bool down = sequence == "\x1b[B" || sequence == "\x1bOB";
    const bool page_up = sequence == "\x1b[5~";
    const bool page_down = sequence == "\x1b[6~";
    if (!editing) {
        if (up) {
            navigate(-1);
        } else if (down) {
            navigate(1);
        } else if (page_up) {
            navigate(-TERMINAL_PAGE_STEP);
        } else if (page_down) {
            navigate(TERMINAL_PAGE_STEP);
        }
        return;
    }
    if (sequence == "\x1b[D" || sequence == "\x1bOD") {
        cursor = tui_previous_character(text, cursor);
    } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
        cursor = tui_next_character(text, cursor);
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        cursor = line_start(text, cursor);
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        const auto end = text.find('\n', cursor);
        cursor = end == string::npos ? text.size() : end;
    } else if (sequence == "\x1b[3~") {
        if (cursor < text.size()) {
            text.erase(cursor, tui_next_character(text, cursor) - cursor);
        }
    } else if (up || page_up) {
        for (int step = 0; step < (page_up ? TERMINAL_PAGE_STEP : 1); ++step) {
            move_cursor_up();
        }
    } else if (down || page_down) {
        for (int step = 0; step < (page_down ? TERMINAL_PAGE_STEP : 1); ++step) {
            move_cursor_down();
        }
    }
}

bool TuiScripts::place_cursor(size_t line, size_t column) {
    if (!visible || !editing || naming || discarding || file_view || trace_view) {
        return false;
    }
    cursor = tui_text_position(text, line, column);
    return true;
}

void TuiScripts::render_buffer(TuiPage& page, size_t columns) {
    const auto position = tui_editor_panel(page.primary, text, cursor, columns, first_column, editing && !naming && !discarding);
    page.status.push_back("line " + to_string(position.row + 1) + ", column " + to_string(position.column + 1));
    page.primary.styles.resize(page.primary.lines.size());
    for (size_t row = 0; row < page.primary.lines.size(); ++row) {
        const auto& line = page.primary.lines[row];
        const auto first = line.find_first_not_of(" \t");
        if (first == string::npos || first_column) {
            continue;
        }
        const auto end = line.find_first_of(" \t", first);
        page.primary.styles[row].push_back({first, (end == string::npos ? line.size() : end) - first, TuiTone::Type});
    }
    const auto& checked = analyze();
    const auto error_line = checked ? 0 : diagnostic_line(checked.error());
    if (error_line && error_line <= page.primary.lines.size()) {
        page.primary.styles[error_line - 1].push_back({0, page.primary.lines[error_line - 1].size(), TuiTone::Error});
    }
    if (first_column) {
        page.status.back() += " | view from column " + to_string(first_column + 1);
    }
}

TuiPage TuiScripts::render(size_t rows, size_t columns) {
    TuiPage page;
    const auto& script = analyze();
    const bool local = script && !experiment_requires_session(*script);
    page.investigation = true;
    page.primary.focused = true;
    page.title = string(file_view ? "Scripts | saved files | buffer: " : "Scripts | ") + (name.empty() ? string("untitled") : name + ".m1t");
    if (text != saved) {
        page.title += " *unsaved*";
    }
    if (local) {
        page.title += " | local";
    } else if (!session) {
        page.title += " | no connection";
    }
    const auto run = access.snapshot ? optional<ExperimentSnapshot>{access.snapshot()} : std::nullopt;
    const bool runnable = can_run(run && run->active());
    page.status.push_back(text.empty() ? "No script content | open a saved script or create one" :
        script ? "Syntax: valid | " + string(runnable ? "execution available" : "execution unavailable") : "Syntax: " + script.error());
    page.status_tones.push_back(script || text.empty() ? TuiTone::Muted : TuiTone::Error);
    if (run) {
        string state;
        TuiTone tone = TuiTone::Muted;
        switch (run->phase) {
            case ExperimentPhase::Idle: state = "Idle"; break;
            case ExperimentPhase::Running: state = "Running"; tone = TuiTone::Value; break;
            case ExperimentPhase::AwaitingPacket: state = "Waiting for packet"; tone = TuiTone::Modified; break;
            case ExperimentPhase::AwaitingReplacement: state = "Interception armed / waiting"; tone = TuiTone::Modified; break;
            case ExperimentPhase::Stopped: state = "Stopped"; break;
            case ExperimentPhase::Completed: state = "Completed steps"; tone = TuiTone::Value; break;
            case ExperimentPhase::Failed: state = "Failed"; tone = TuiTone::Error; break;
            case ExperimentPhase::TimedOut: state = "Timed out"; tone = TuiTone::Error; break;
        }
        page.status.push_back("Runner: " + state + (run->run_id ? " | run #" + to_string(run->run_id) +
            (run->session ? " | session #" + to_string(run->session) : " | local") : ""));
        page.status_tones.push_back(tone);
        if (run->phase == ExperimentPhase::Stopped && run->message != "stopped" && !run->message.empty()) {
            page.status.push_back("Run stopped: " + terminal_text(run->message, 256));
            page.status_tones.push_back(TuiTone::Muted);
        }
        if (run->queued || run->write_failed) {
            page.status.push_back("Transport: queued " + to_string(run->queued) + " | written " + to_string(run->written) +
                " | failed " + to_string(run->write_failed) + " | acceptance unknown");
            page.status_tones.push_back(run->write_failed ? TuiTone::Error : TuiTone::Muted);
        }
        if (run->phase == ExperimentPhase::Failed || run->phase == ExperimentPhase::TimedOut) {
            page.status.push_back("Submitted run error" + (run->failure_source_line ? " at line " + to_string(run->failure_source_line) : "") + ": " + terminal_text(run->message, 256));
            page.status_tones.push_back(TuiTone::Error);
        }
    } else {
        page.status.push_back("Runner: " + (access.status ? access.status() : "unavailable"));
        page.status_tones.push_back(TuiTone::Muted);
    }
    if (run && run->run_id && run->run_id == submitted_run) {
        page.status.push_back("Submitted: " + submitted_name + (submitted_text == text ? " | buffer matches" : " | buffer differs; run uses its accepted snapshot"));
        page.status_tones.push_back(TuiTone::Muted);
    }
    if (file_view && !access.directory.empty()) {
        page.status.push_back("Directory: " + access.directory.string());
    }
    page.message = message;
    page.message_tone = message_error ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {"Arrows scroll | Esc back | Unsaved edits are retained"};
    page.primary.wrap = false;
    if (file_view) {
        page.primary.title = "Saved scripts";
        page.primary.selectable = true;
        page.primary.double_click_opens = true;
        for (const auto& file : files) {
            const string state = file == name + ".m1t" ? (text == saved ? "  [loaded]" : "  [modified buffer]") : "";
            page.primary.lines.push_back(file + state);
        }
        page.secondary.title = "Script context";
        page.secondary.lines = {files.empty() ? "No saved scripts" : "Selected file: " + files[selected],
            "Working buffer: " + (name.empty() ? string("untitled") : name + ".m1t"),
            string("Buffer: ") + (name.empty() ? "not saved" : text == saved ? "saved snapshot" : "modified; not saved"), "Format: .m1t experiment script"};
        if (!files.empty()) {
            if (preview_name != files[selected]) {
                preview_name = files[selected];
                auto contents = read_script(access.directory / preview_name);
                preview_text = contents ? move(*contents) : "";
                preview_error = contents ? "" : contents.error();
            }
            if (!preview_error.empty()) {
                page.secondary.lines.push_back(preview_error);
            } else {
                page.secondary.lines.push_back("Selected file preview | opening does not execute:");
                const auto preview = wrap_terminal_lines(preview_text, MAXIMUM_PANEL_LINE_CHARACTERS);
                page.secondary.lines.insert(page.secondary.lines.end(), preview.begin(), preview.begin() + std::min(size_t{6}, preview.size()));
            }
        }
        if (!files.empty() && files[selected] == name + ".m1t" && text.starts_with('#')) {
            page.secondary.lines.push_back("Buffer note: " + terminal_text(string_view(text).substr(1, text.find('\n') - 1), 160));
        }
        page.resizable = !files.empty();
        page.stacked = columns < 110;
        page.primary_columns = columns * 45 / 100;
        page.shortcuts = {"Click selects | Double-click/Enter opens | Opening a script does not run it"};
        if (files.empty()) {
            page.primary.selectable = false;
            page.primary.double_click_opens = false;
            page.primary.lines = {"No saved scripts. (._.)"};
            page.primary.compact = true;
            page.secondary = {};
        } else {
            page.primary.selected = selected;
        }
    } else if (trace_view) {
        page.primary.title = "Execution trace";
        if (access.trace) {
            page.primary.lines = access.trace();
        }
        if (page.primary.lines.empty()) {
            page.primary.lines = {"No execution trace retained."};
        }
        const size_t count = page.primary.lines.size();
        const size_t visible = tui_panel_rows(page, rows);
        trace_offset = std::min(trace_offset, count > visible ? count - visible : 0);
        const size_t end = count - trace_offset;
        page.primary.offset = end > visible ? end - visible : 0;
    } else {
        page.primary.title = editing ? "Editing script" : "Script buffer | " + string(name.empty() ? "not saved" : text == saved ? "saved snapshot" : "modified");
        render_buffer(page, columns);
    }
    if (file_view) {
        page.actions = {{"Enter Open script", '\r', !files.empty()}, {"n New script", 'n', text == saved}, {"f Script buffer", 'f'},
            {"s Save buffer", 's', text != saved}, {"t Last run", 't'}, {"D Remove file", 'D', !files.empty()}, {"l Reload buffer", 'l', !name.empty() && text == saved}, {"y Copy script", 'y', !files.empty()}};
    } else {
        page.actions = {{"e Edit", 'e'}, {"f Saved scripts", 'f'}, {"n New script", 'n', text == saved}, {trace_view ? "t Script buffer" : "t Trace", 't'}};
        if (access.stop && (!run || run->active())) {
            page.actions.push_back({"x Stop", 'x'});
        }
    }
    if (!file_view && !trace_view) {
        const bool needs_save = text != saved || name.empty();
        page.actions.insert(page.actions.begin(), {needs_save ? "R Save and run" : "r Run", static_cast<unsigned char>(needs_save ? 'R' : 'r'), runnable});
        page.actions.push_back({"Ctrl+S Save", TERMINAL_KEY_SAVE});
        if (!name.empty()) {
            page.actions.push_back({"s Save as", 's'});
        }
        if (text != saved) {
            page.actions.push_back({"d Discard", 'd'});
        } else if (!name.empty()) {
            page.actions.push_back({"l Reload file", 'l'});
        }
        if ((!script && diagnostic_line(script.error())) || (run && run->failure_source_line && submitted_text == text)) {
            page.actions.push_back({"g Error position", 'g'});
        }
        if (!text.empty()) {
            page.actions.push_back({"y Copy script", 'y'});
        }
    }
    if (!file_view && run && (run->phase == ExperimentPhase::Failed || run->phase == ExperimentPhase::TimedOut || run->write_failed) && !input_active()) {
        page.secondary.title = "Last run error | #" + to_string(run->run_id);
        page.secondary.lines = wrap_terminal_lines(run->message + (run->write_error.empty() ? "" : "\n" + run->write_error), 4096);
        for (const auto& line : page.secondary.lines) {
            page.secondary.styles.push_back({{0, line.size(), TuiTone::Error}});
        }
        page.stacked = columns < 110;
    }
    if (removing) {
        page.prompt = "Remove " + removing_file + "? Working buffer is retained.";
        page.actions = {{"Enter Remove file", '\r', true, false, true}, {"Esc Keep file", TERMINAL_KEY_ESCAPE}};
    } else if (naming) {
        page.prompt = string(pending_run ? "Save and run as (without .m1t): " : "Save name (without .m1t): ") + input.substr(0, name_cursor) + '_' + input.substr(name_cursor);
        page.actions = {{pending_run ? "Enter Save and run" : "Enter Save", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    } else if (discarding) {
        page.prompt = "Discard unsaved edits? y/N";
        page.actions = {{"y Discard", 'y'}, {"n Keep", 'n'}};
    } else if (editing) {
        page.shortcuts = {"Click to position | Arrows/Home/End/Delete | Enter newline | Ctrl+U clear",
            "Ctrl+E finish | Ctrl+S save | Ctrl+G save and run | Shift+drag: terminal selection"};
        page.actions = {{"Ctrl+E Finish", TERMINAL_KEY_FINISH}, {"Ctrl+S Save", TERMINAL_KEY_SAVE}, {"Ctrl+G Save and run", 7, runnable}, {"Esc Finish", TERMINAL_KEY_ESCAPE}};
    }
    return page;
}

}
