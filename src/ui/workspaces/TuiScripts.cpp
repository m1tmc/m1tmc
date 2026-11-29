// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiScripts.hpp"

#include "control/ExperimentScript.hpp"
#include "platform/Files.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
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

}

TuiScripts::TuiScripts(ScriptWorkspaceAccess access) : access(move(access)) {
}

void TuiScripts::open(optional<uint64_t> value) {
    refresh(value);
    visible = true;
    refresh_files();
}

void TuiScripts::close() {
    discarding = false;
    cancel_input();
    visible = false;
}

void TuiScripts::refresh(optional<uint64_t> value, optional<SessionSnapshot> current) {
    session = value;
    connection = move(current);
}

std::optional<std::int32_t> TuiScripts::execution_protocol() const {
    const auto& script = analyze();

    return script ? std::optional<std::int32_t>(script->protocol_version) : std::nullopt;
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
            refresh_files();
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
            refresh_files();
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

void TuiScripts::escape(string_view sequence) {
    if (naming) {
        tui_edit_text(input, name_cursor, sequence);
        return;
    }

    if (discarding || removing) {
        return;
    }

    if (!editing) {
        if (const auto amount = terminal_vertical_step(sequence)) {
            navigate(*amount);
        }

        return;
    }

    if (sequence == "\x1b[5~") {
        cursor = tui_move_text_lines(text, cursor, -TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        cursor = tui_move_text_lines(text, cursor, TERMINAL_PAGE_STEP);
    } else {
        tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);
    }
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
        cursor = tui_move_text_lines(text, cursor, amount);
    }
}

bool TuiScripts::place_cursor(size_t line, size_t column) {
    if (!visible || !editing || naming || discarding || file_view || trace_view) {
        return false;
    }

    cursor = tui_text_position(text, line, column);

    return true;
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

void TuiScripts::refresh_files() {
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

        if (
            entry.path().extension() == ".m1t" &&
            valid_name(entry.path().stem().string()) &&
            std::filesystem::is_regular_file(entry.symlink_status(error))
        ) {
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
    refresh_files();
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

    return session && (!connection || (
        connection->ready &&
        connection->encrypted &&
        connection->inspecting &&
        connection->state == ProtocolState::Play &&
        connection->protocol == script->protocol_version
    ));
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
        if (access.snapshot && access.snapshot().active()) {
            message = "A script is already running. Stop it before starting another.";
        } else if (!script->input_types.empty() || !script->event_input.empty()) {
            message = "This script requires bound input or an observed event context.";
        } else {
            message = "Execution requires a ready connection matching this script's protocol.";
        }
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

        const auto begin = tui_line_start(text, cursor);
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

void TuiScripts::insert(unsigned char value) {
    text_input.insert(text, cursor, value, MAXIMUM_SCRIPT_BYTES, TuiTextLines::Multiple);

    if (text_input.failed()) {
        message = text_input.error();
        message_error = true;
    }
}

expected<string, string> TuiScripts::read_script(const path& file) {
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

size_t TuiScripts::diagnostic_line(string_view message) {
    if (!message.starts_with("Line ")) {
        return 0;
    }

    size_t line = 0;
    const auto parsed = std::from_chars(message.data() + 5, message.data() + message.size(), line);

    return parsed.ec == std::errc{} ? line : 0;
}

path default_script_directory() {
    const auto directory = configuration_directory();

    return directory.empty() ? std::filesystem::current_path() / "m1tmc-scripts" : directory / "scripts";
}

}
