// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiScripts.hpp"

#include "ui/localization/Localization.hpp"

#include "control/ProgramEvents.hpp"
#include "control/Program.hpp"
#include "platform/Files.hpp"
#include "ui/components/TuiLayout.hpp"

#include <algorithm>
#include <charconv>
#include <expected>
#include <fstream>
#include <utility>

namespace m1tmc {

using std::expected;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_SCRIPT_NAME_BYTES = 64;
constexpr size_t MAXIMUM_SAVED_SCRIPTS = 128;
constexpr size_t MAXIMUM_SCRIPT_DIRECTORY_ENTRIES = 4096;

bool valid_name(string_view name) {
    if (name.empty() || name.size() > MAXIMUM_SCRIPT_NAME_BYTES || name.front() == ' ' || name.back() == ' ' || !valid_tui_utf8(name)) {
        return false;
    }

    for (size_t index = 0; index < name.size(); ++index) {
        const auto value = static_cast<unsigned char>(name[index]);
        if (value >= 0x80) {
            if (value == 0xc2 && static_cast<unsigned char>(name[index + 1]) < 0xa0) {
                return false;
            }
            continue;
        }

        const bool lower = value >= 'a' && value <= 'z';
        const bool upper = value >= 'A' && value <= 'Z';
        const bool digit = value >= '0' && value <= '9';
        if (!lower && !upper && !digit && value != ' ' && value != '_' && value != '-') {
            return false;
        }
    }

    return true;
}

}

TuiScripts::TuiScripts(ScriptWorkspaceAccess access) : access(std::move(access)) {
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
    connection = std::move(current);
}

std::function<bool(const SessionSnapshot&)> TuiScripts::session_filter() const {
    const auto& script = analyze();

    if (!script || !program_requires_session(*script)) {
        return {};
    }

    const auto matches = [protocol = script->protocol_version](const SessionSnapshot& candidate) {
        return candidate.protocol && (protocol ? *candidate.protocol == protocol : is_supported_interception_protocol(*candidate.protocol));
    };
    if (script->handlers.empty()) {
        return [matches](const SessionSnapshot& candidate) {
            return matches(candidate) &&
                candidate.state == ProtocolState::Play &&
                candidate.inspecting &&
                candidate.ready &&
                candidate.encrypted;
        };
    }

    const auto state = script->handlers.front().state;
    const bool observing = program_accepts_observation_session(*script);
    return [matches, state, observing](const SessionSnapshot& candidate) {
        return matches(candidate) &&
            candidate.state == state &&
            (candidate.can_run_packet_handler() || (observing && candidate.can_observe_entities()));
    };
}

bool TuiScripts::input_active() const {
    return editing || naming || binding_inputs || discarding || removing;
}

void TuiScripts::cancel_input() {
    binding_inputs = false;
    pending_run = false;
    removing = false;
    removing_file.clear();
    removing_contents.clear();

    if (discarding) {
        discarding = false;
        message = community_messages().text("tui.scripts.discard_cancelled_buffer_retained");
        message_error = false;
        return;
    }

    editing = false;
    naming = false;
    discarding = false;
    input.clear();
    name_input.reset();
    message_error = false;
    message.clear();
    run_blocked = false;
}

void TuiScripts::key(unsigned char value) {
    run_blocked = false;
    if (binding_inputs) {
        if (value == '\r' || value == '\n') {
            const auto values = parse_program_inputs(input);

            if (!values || !name_input.ready()) {
                message = !name_input.ready() ? name_input.error() : values.error();
                message_error = true;
                return;
            }

            run_buffer(false, &*values);
        } else {
            name_key(value);
        }

        return;
    }

    if (removing) {
        if (value == '\r' || value == '\n') {
            const auto current = read_script(script_path(removing_file));

            if (!current || *current != removing_contents) {
                message = community_messages().text("tui.scripts.file_changed_or_became_unavailable_cancel_and_select_it");
                message_error = true;
                return;
            }

            std::error_code error;

            if (!std::filesystem::remove(script_path(removing_file), error) || error) {
                message = community_messages().text("tui.scripts.cannot_remove_script", {{"error_message", error.message()}});
                message_error = true;
                return;
            }

            if (removing_file == name + ".m1t") {
                name.clear();
                saved.clear();
            }

            removing = false;
            message = community_messages().text("tui.scripts.script_file_removed_working_buffer_retained_nothing_executed");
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
            message = community_messages().text("tui.scripts.unsaved_edits_discarded");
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
                message = community_messages().text("tui.scripts.save_or_discard_unsaved_edits_first");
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
            message.clear();
            message_error = false;
            file_view = !file_view;
            trace_view = false;
            refresh_files();
            break;
        case 't':
            message.clear();
            message_error = false;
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
                message_error = !analyze();
                if (message_error && !file_view && !trace_view) {
                    message.clear();
                }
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

                if (active && access.snapshot().phase == ProgramPhase::Stopped) {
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
    if (naming || binding_inputs) {
        if (message_error && name_input.ready()) {
            message.clear();
            message_error = false;
        }

        const auto limit = binding_inputs ? MAXIMUM_SCRIPT_INPUT_BYTES : MAXIMUM_SCRIPT_NAME_BYTES;
        const auto lines = binding_inputs ? TuiTextLines::Whitespace : TuiTextLines::Single;
        name_input.insert(input, name_cursor, value, limit, lines);

        if (name_input.failed()) {
            message = name_input.error();
            message_error = true;
        }
    } else if (editing && !discarding) {
        insert(value);
    }
}

void TuiScripts::escape(string_view sequence) {
    if (naming || binding_inputs) {
        tui_edit_text(input, name_cursor, sequence);
        return;
    }

    if (discarding || removing) {
        return;
    }

    if (!editing) {
        if (const auto amount = terminal_vertical_step(sequence)) {
            navigate(*amount);
        } else if (!file_view && !trace_view) {
            if (sequence == "\x1b[D" && cursor > tui_line_start(text, cursor)) {
                cursor = tui_previous_character(text, cursor);
            } else if (sequence == "\x1b[C" && cursor < text.size() && text[cursor] != '\n' && text[cursor] != '\r') {
                cursor = tui_next_character(text, cursor);
            } else if (sequence == "\x1b[H" || sequence == "\x1b[F") {
                tui_edit_text(text, cursor, sequence, TuiTextLines::Multiple);
            }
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
        trace_offset = static_cast<size_t>(std::max(0LL, static_cast<long long>(trace_offset) - amount));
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

std::vector<string> TuiScripts::trace_lines(const optional<ProgramSnapshot>& run) const {
    auto lines = access.trace ? access.trace() : std::vector<string>{};

    if (!run) {
        return lines;
    }

    if (run->run_id == submitted_run && run->output) {
        if (run->output->omitted) {
            lines.push_back(community_messages().text("tui.scripts.earlier_results_omitted", {{"count", to_string(run->output->omitted)}}));
        }
        for (const auto& entry : run->output->entries) {
            lines.push_back("show [" + to_string(entry->line) + "] " + ProgramTrace::bounded_line(entry->display(), 512));
        }
    }

    if (access.status && (!run->handlers.empty() || run->datasets.ready || run->datasets.accepted || run->datasets.rejected || run->deliveries.accepted)) {
        lines.push_back(access.status());
    }

    return lines;
}

string TuiScripts::copy_selection() const {
    if (file_view && selected < files.size()) {
        return read_script(script_path(files[selected])).value_or("");
    }

    if (trace_view) {
        const auto run = access.snapshot ? optional<ProgramSnapshot>{access.snapshot()} : std::nullopt;
        string result;

        for (const auto& line : trace_lines(run)) {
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
        message = community_messages().text("tui.scripts.script_workspace_unavailable");
        return;
    }

    std::filesystem::directory_iterator entries(access.directory, error), end;

    if (error) {
        message = error == std::errc::no_such_file_or_directory ? "" : community_messages().text("tui.scripts.cannot_read_script_directory", {{"error_message", error.message()}});
        message_error = !message.empty();
        return;
    }

    size_t scanned = 0;

    for (; entries != end && !error; entries.increment(error)) {
        if (++scanned > MAXIMUM_SCRIPT_DIRECTORY_ENTRIES) {
            message = community_messages().text("tui.scripts.directory_scan_limit_reached_showing_retained_scripts");
            break;
        }

        const auto& entry = *entries;

        if (entry.path().extension() != ".m1t" || !std::filesystem::is_regular_file(entry.symlink_status(error))) {
            continue;
        }

        const auto stem = entry.path().stem().u8string();
        const string filename(stem.begin(), stem.end());
        if (valid_name(filename)) {
            files.push_back(filename + ".m1t");
        }

        if (files.size() == MAXIMUM_SAVED_SCRIPTS) {
            message = community_messages().text("tui.scripts.showing_at_most_128_saved_scripts");
            break;
        }
    }

    std::sort(files.begin(), files.end());
    const auto found = std::find(files.begin(), files.end(), previous);
    selected = found != files.end() ? static_cast<size_t>(found - files.begin()) : 0;
}

void TuiScripts::load(const string& filename) {
    if (text != saved) {
        message = community_messages().text("tui.scripts.unsaved_edits_save_or_discard_before_loading_another_script");
        return;
    }

    auto contents = read_script(script_path(filename));

    if (!contents) {
        message = contents.error();
        message_error = true;
        return;
    }

    if (const auto format = check_script_format(*contents); !format) {
        message = format.error();
        message_error = true;
        return;
    }

    saved = std::move(*contents);
    text = saved;

    text_input.reset();
    name = filename.substr(0, filename.size() - string_view(".m1t").size());
    cursor = 0;
    first_column = 0;
    file_view = false;
    trace_view = false;

    message = community_messages().text("tui.scripts.loaded_nothing_executed");
    message_error = false;
}

void TuiScripts::save() {
    message_error = true;

    if (!text_input.ready() || !name_input.ready()) {
        message = !text_input.ready() ? text_input.error() : name_input.error();
        return;
    }

    if (!valid_name(input)) {
        message = community_messages().text("tui.scripts.name_1_64_ascii_letters_digits_underscores_or_hyphens");
        return;
    }

    if (access.directory.empty()) {
        message = community_messages().text("tui.scripts.script_workspace_unavailable");
        return;
    }

    std::error_code error;
    std::filesystem::create_directories(access.directory, error);

    if (error) {
        message = community_messages().text("tui.scripts.cannot_create_script_directory", {{"error_message", error.message()}});
        return;
    }

    const auto destination = script_path(input + ".m1t");

    if (input != name && std::filesystem::exists(destination, error)) {
        message = community_messages().text("tui.scripts.name_already_exists_choose_another_name_or_load_that");
        return;
    }

    if (input == name) {
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(destination, error))) {
            message = community_messages().text("tui.scripts.saved_file_unavailable_choose_a_new_name_to_keep");
            return;
        }

        std::ifstream current(destination, std::ios::binary);
        string contents(saved.size() + 1, '\0');

        if (!current.is_open()) {
            message = community_messages().text("tui.scripts.cannot_check_saved_file_buffer_retained");
            return;
        }

        current.read(contents.data(), static_cast<std::streamsize>(contents.size()));
        contents.resize(static_cast<size_t>(current.gcount()));

        if (current.bad() || contents != saved) {
            message = community_messages().text("tui.scripts.file_changed_externally_reload_after_discarding_or_save_under");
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
    message = community_messages().text("tui.scripts.saved_m1t_nothing_executed", {{"name", name}});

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
        message = community_messages().text("tui.scripts.save_or_discard_this_script_s_unsaved_edits_before");
        message_error = true;
        return;
    }

    const auto contents = read_script(script_path(files[selected]));

    if (!contents) {
        message = contents.error();
        message_error = true;
        return;
    }

    message.clear();
    message_error = false;
    removing_file = files[selected];
    removing_contents = *contents;
    removing = true;
}

const expected<Program, string>& TuiScripts::analyze() const {
    if (!analysis || analyzed_text != text) {
        analysis = parse_program(text);
        analyzed_text = text;
    }

    return *analysis;
}

bool TuiScripts::can_run(bool running) const {
    const auto& script = analyze();

    if (!text_input.ready() || !script || !access.run) {
        return false;
    }

    if (running) {
        return false;
    }

    const auto compatible = session_filter();
    return !compatible || (session && (!connection || compatible(*connection)));
}

void TuiScripts::run_buffer(bool save_first, const ProgramInputs* supplied) {
    message_error = true;

    if (file_view || trace_view) {
        message = community_messages().text("tui.scripts.open_the_script_buffer_before_running");
        return;
    }

    if (!text_input.ready()) {
        message = text_input.error();
        return;
    }

    const auto& script = analyze();

    if (!script) {
        message.clear();
        return;
    }

    const auto run = access.snapshot ? std::optional<ProgramSnapshot>{access.snapshot()} : std::nullopt;
    if (!can_run(run && (run->active() || run->outputs_pending()))) {
        message.clear();
        run_blocked = true;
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
        message = community_messages().text("tui.scripts.save_the_script_or_choose_save_and_run");
        return;
    }

    if (!script->input_types.empty() && !supplied) {
        editing = false;
        binding_inputs = true;
        name_input.reset();
        input.clear();
        name_cursor = 0;
        message_error = false;
        message.clear();

        if (!script->input_defaults.empty()) {
            input = nlohmann::json(script->input_defaults).dump();
            name_cursor = input.size();
        }
        for (const auto& [key, type] : script->input_types) {
            message += key + " (" + type + ") ";
        }

        return;
    }

    const ProgramInputs empty;
    const auto& values = supplied ? *supplied : empty;

    if (const auto checked = validate_program_inputs(*script, values); !checked) {
        message = checked.error();
        return;
    }

    const bool live = program_requires_session(*script) || program_inputs_require_session(values);

    if (live && !session) {
        message = community_messages().text("tui.scripts.execution_requires_a_ready_connection_matching_this_script_s");
        return;
    }

    const auto previous = access.snapshot ? access.snapshot().run_id : 0;
    message = access.run(live ? *session : 0, text, values);
    message_error = access.snapshot && access.snapshot().run_id == previous;

    if (!message_error) {
        binding_inputs = false;
        input.clear();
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
        message = community_messages().text("tui.scripts.no_error_position_in_this_buffer_run_errors_refer");
        return;
    }

    message.clear();
    message_error = false;
    cursor = tui_text_position(text, line - 1, 0);
    file_view = false;
    trace_view = false;
    editing = true;
    first_column = 0;
}

void TuiScripts::name_key(unsigned char value) {
    if (message_error && name_input.ready()) {
        message.clear();
        message_error = false;
    }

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
    if (text_input.ready() || value == TERMINAL_KEY_CLEAR) {
        message.clear();
        message_error = false;
    }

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

        if (insertion.size() > MAXIMUM_PROGRAM_BYTES - text.size()) {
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
    run_blocked = false;
    if (text_input.ready()) {
        message.clear();
        message_error = false;
    }
    text_input.insert(text, cursor, value, MAXIMUM_PROGRAM_BYTES, TuiTextLines::Multiple);

    if (text_input.failed()) {
        message = text_input.error();
        message_error = true;
    }
}

path TuiScripts::script_path(string_view filename) const {
    return access.directory / std::u8string(filename.begin(), filename.end());
}

expected<string, string> TuiScripts::read_script(const path& file) {
    std::error_code error;

    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(file, error))) {
        return unexpected(community_messages().text("tui.scripts.script_must_be_an_available_regular_file_not_a"));
    }

    std::ifstream stream(file, std::ios::binary);
    string contents(MAXIMUM_PROGRAM_BYTES + 1, '\0');
    stream.read(contents.data(), static_cast<std::streamsize>(contents.size()));

    if (!stream.is_open() || stream.bad() || (!stream && !stream.eof()) || stream.gcount() > static_cast<std::streamsize>(MAXIMUM_PROGRAM_BYTES)) {
        return unexpected(community_messages().text("tui.scripts.cannot_read_script_or_file_exceeds_64_kib"));
    }

    contents.resize(static_cast<size_t>(stream.gcount()));

    if (!valid_tui_utf8(contents)) {
        return unexpected(community_messages().text("tui.scripts.script_file_contains_invalid_utf_8_buffer_unchanged"));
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
