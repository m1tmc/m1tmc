// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiScripts.hpp"

#include <algorithm>

namespace m1tmc {

using std::optional;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;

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
    string syntax;

    if (text.empty()) {
        syntax = "No script content | open a saved script or create one";
    } else if (script) {
        syntax = "Syntax: valid | " + string(runnable ? "execution available" : "execution unavailable");
    } else {
        syntax = "Syntax: " + script.error();
    }

    page.status.push_back(syntax);
    page.status_tones.push_back(script || text.empty() ? TuiTone::Muted : TuiTone::Error);

    if (run) {
        string state;
        TuiTone tone = TuiTone::Muted;

        switch (run->phase) {
            case ExperimentPhase::Idle:
                state = "Idle";
                break;
            case ExperimentPhase::Running:
                state = "Running";
                tone = TuiTone::Value;
                break;
            case ExperimentPhase::AwaitingPacket:
                state = "Waiting for packet";
                tone = TuiTone::Modified;
                break;
            case ExperimentPhase::AwaitingReplacement:
                state = "Interception armed / waiting";
                tone = TuiTone::Modified;
                break;
            case ExperimentPhase::Stopped:
                state = "Stopped";
                break;
            case ExperimentPhase::Completed:
                state = "Completed steps";
                tone = TuiTone::Value;
                break;
            case ExperimentPhase::Failed:
                state = "Failed";
                tone = TuiTone::Error;
                break;
            case ExperimentPhase::TimedOut:
                state = "Timed out";
                tone = TuiTone::Error;
                break;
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
            string state;

            if (file == name + ".m1t") {
                state = text == saved ? "  [loaded]" : "  [modified buffer]";
            }

            page.primary.lines.push_back(file + state);
        }

        page.secondary.title = "Script context";
        page.secondary.lines = {
            files.empty() ? "No saved scripts" : "Selected file: " + files[selected],
            "Working buffer: " + (name.empty() ? string("untitled") : name + ".m1t"),
            string("Buffer: ") + (name.empty() ? "not saved" : text == saved ? "saved snapshot" : "modified; not saved"),
            "Format: .m1t experiment script"
        };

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
        if (editing) {
            page.primary.title = "Editing script";
        } else {
            const string state = name.empty() ? "not saved" : text == saved ? "saved snapshot" : "modified";
            page.primary.title = "Script buffer | " + state;
        }

        render_buffer(page, columns);
    }

    if (file_view) {
        page.actions = {
            {"Enter Open script", '\r', !files.empty()},
            {"n New script", 'n', text == saved},
            {"f Script buffer", 'f'},
            {"s Save buffer", 's', text != saved},
            {"t Last run", 't'},
            {"D Remove file", 'D', !files.empty()},
            {"l Reload buffer", 'l', !name.empty() && text == saved},
            {"y Copy script", 'y', !files.empty()}
        };
    } else {
        page.actions = {
            {"e Edit", 'e'},
            {"f Saved scripts", 'f'},
            {"n New script", 'n', text == saved},
            {trace_view ? "t Script buffer" : "t Trace", 't'}
        };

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

    if (
        !file_view &&
        run &&
        (run->phase == ExperimentPhase::Failed || run->phase == ExperimentPhase::TimedOut || run->write_failed) &&
        !input_active()
    ) {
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
        page.shortcuts = {
            "Click to position | Arrows/Home/End/Delete | Enter newline | Ctrl+U clear",
            "Ctrl+E finish | Ctrl+S save | Ctrl+G save and run | Shift+drag: terminal selection"
        };
        page.actions = {
            {"Ctrl+E Finish", TERMINAL_KEY_FINISH},
            {"Ctrl+S Save", TERMINAL_KEY_SAVE},
            {"Ctrl+G Save and run", 7, runnable},
            {"Esc Finish", TERMINAL_KEY_ESCAPE}
        };
    }

    return page;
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

}
