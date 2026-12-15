// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiScripts.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>

namespace m1tmc {

using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;

TuiPage TuiScripts::render(size_t rows, size_t columns) {
    TuiPage page;
    const auto& script = analyze();
    const bool local = script && !program_requires_session(*script);
    page.investigation = true;
    page.primary.focused = true;
    page.title = string(file_view ? community_messages().text("tui.scripts.scripts_saved_files_buffer") : community_messages().text("tui.scripts.scripts")) + (name.empty() ? community_messages().text("tui.scripts.untitled") : name + ".m1t");

    if (text != saved) {
        page.title += community_messages().text("tui.scripts.unsaved");
    }

    if (local) {
        page.title += community_messages().text("tui.scripts.local");
    } else if (script && !session) {
        page.title += community_messages().text("tui.scripts.no_connection");
    }

    const auto run = access.snapshot ? optional<ProgramSnapshot>{access.snapshot()} : std::nullopt;
    const bool busy = run && (run->active() || run->outputs_pending());
    const bool runnable = can_run(busy);
    const bool submitted = run && run->run_id && run->run_id == submitted_run;
    const bool changed = submitted && (submitted_text != text || submitted_name != name + ".m1t");

    if (!file_view && !trace_view && !text.empty()) {
        if (!script) {
            const auto syntax = community_messages().text("tui.scripts.syntax", {{"script_error", script.error()}});
            const auto lines = wrap_terminal_lines(syntax, columns);
            const auto count = std::min(lines.size(), size_t{2});
            page.status.insert(page.status.end(), lines.begin(), lines.begin() + count);
            page.status_tones.resize(count, TuiTone::Error);
        } else if (!busy && !runnable && access.run && text_input.ready() && !run_blocked) {
            page.status.push_back(community_messages().text("tui.scripts.syntax_valid_execution_unavailable"));
            page.status_tones.push_back(TuiTone::Modified);
        } else if (editing || !submitted || changed) {
            page.status.push_back(community_messages().text("tui.scripts.syntax_valid_execution_available"));
            page.status_tones.push_back(TuiTone::Muted);
        }
    }

    if (run && run->phase != ProgramPhase::Idle) {
        string state;
        TuiTone tone = TuiTone::Muted;

        switch (run->phase) {
            case ProgramPhase::Idle:
                state = community_messages().text("tui.scripts.idle");
                break;
            case ProgramPhase::Running:
                state = run->listening ? community_messages().text("tui.scripts.listening") : community_messages().text("tui.scripts.running");
                tone = TuiTone::Value;
                break;
            case ProgramPhase::AwaitingPacket:
                state = community_messages().text("tui.scripts.waiting_for_packet");
                tone = TuiTone::Modified;
                break;
            case ProgramPhase::AwaitingReplacement:
                state = community_messages().text("tui.scripts.interception_armed_waiting");
                tone = TuiTone::Modified;
                break;
            case ProgramPhase::Stopped:
                state = community_messages().text("tui.connection.stopped_2");
                break;
            case ProgramPhase::Completed:
                state = run->outputs_pending() || run->queued > run->written ? community_messages().text("tui.scripts.completed_steps") : community_messages().text("tui.scripts.completed");
                tone = TuiTone::Value;
                break;
            case ProgramPhase::Failed:
                state = community_messages().text("tui.experimentstyle.failed");
                tone = TuiTone::Error;
                break;
            case ProgramPhase::TimedOut:
                state = community_messages().text("tui.scripts.timed_out");
                tone = TuiTone::Error;
                break;
        }

        if (run->preparing) {
            state = community_messages().text("tui.scripts.preparing");
            tone = TuiTone::Modified;
        }

        string summary = community_messages().text("tui.scripts.runner_2", {{"state", state}});
        if (run->run_id) {
            summary = run->session
                ? community_messages().text("tui.scripts.runner_run_session", {{"state", state}, {"run_run_id", to_string(run->run_id)}, {"run_session", to_string(run->session)}})
                : community_messages().text("tui.scripts.runner_run_local", {{"state", state}, {"run_run_id", to_string(run->run_id)}});
        }
        page.status.push_back(summary);
        page.status_tones.push_back(tone);

        if (run->phase == ProgramPhase::Stopped && run->message != community_messages().text("tui.scripts.stopped_2") && !run->message.empty()) {
            page.status.push_back(community_messages().text("tui.scripts.run_stopped", {{"run_message", terminal_text(run->message, 256)}}));
            page.status_tones.push_back(TuiTone::Muted);
        }

        if (!run->active() && run->outputs_pending()) {
            page.status.push_back(community_messages().text("tui.scripts.pending_outputs"));
            page.status_tones.push_back(TuiTone::Modified);
        }

        if (!run->handlers.empty()) {
            ProgramEventStats events;
            for (const auto& handler : run->handlers) {
                events.invoked += handler.invoked;
                events.pending += handler.pending;
                events.skipped += handler.skipped;
                events.dropped += handler.dropped;
            }

            page.status.push_back(community_messages().text("tui.scripts.event_counts", {
                {"invoked", to_string(events.invoked)},
                {"pending", to_string(events.pending)},
                {"skipped", to_string(events.skipped)},
                {"dropped", to_string(events.dropped)},
                {"lost", to_string(run->lost_observations)}
            }));
            page.status_tones.push_back(events.dropped || run->lost_observations ? TuiTone::Error : TuiTone::Muted);
        }

        const auto& data = run->datasets;
        if (data.ready || data.accepted || data.rejected || data.overflow) {
            page.status.push_back(community_messages().text("tui.scripts.row_counts", {
                {"committed", to_string(data.committed)},
                {"pending", to_string(data.pending())},
                {"failed", to_string(data.failed)},
                {"rejected", to_string(data.rejected)},
                {"cancelled", to_string(data.cancelled)}
            }));
            page.status_tones.push_back(data.failed || data.rejected || data.overflow ? TuiTone::Error : data.pending() || data.cancelled ? TuiTone::Modified : TuiTone::Value);
        }

        const auto& http = run->deliveries;
        if (http.accepted || http.overflow || http.invalid) {
            page.status.push_back(community_messages().text("tui.scripts.http_counts", {
                {"acknowledged", to_string(http.succeeded)},
                {"pending", to_string(http.pending())},
                {"failed", to_string(http.failed)},
                {"uncertain", to_string(http.uncertain)}
            }));
            page.status_tones.push_back(http.failed || http.uncertain || http.overflow || http.invalid || http.expired ? TuiTone::Error : http.pending() ? TuiTone::Modified : TuiTone::Value);
        }

        if (run->queued || run->write_failed) {
            page.status.push_back(community_messages().text("tui.scripts.transport_queued_written_failed_acceptance_unknown", {{"run_queued", to_string(run->queued)}, {"run_written", to_string(run->written)}, {"run_write_failed", to_string(run->write_failed)}}));
            page.status_tones.push_back(run->write_failed ? TuiTone::Error : TuiTone::Muted);
        }

        const bool failed = run->phase == ProgramPhase::Failed || run->phase == ProgramPhase::TimedOut;
        if (failed && (file_view || input_active()) && !changed) {
            page.status.push_back(community_messages().text("tui.scripts.submitted_run_error_2", {{"run_message", terminal_text(run->message, 256)}}));
            page.status_tones.push_back(TuiTone::Error);
        }
    } else if (!run) {
        page.status.push_back(access.status ? community_messages().text("tui.scripts.runner_2", {{"state", access.status()}}) : community_messages().text("tui.scripts.runner_unavailable"));
        page.status_tones.push_back(TuiTone::Muted);
    }

    if (changed) {
        page.status.push_back(community_messages().text("tui.scripts.submitted_buffer_differs_run_uses_its_accepted_snapshot", {{"submitted_name", submitted_name}}));
        page.status_tones.push_back(TuiTone::Muted);
    }

    if (file_view && !access.directory.empty()) {
        page.status.push_back(community_messages().text("tui.campaigns.directory", {{"directory_string", access.directory.string()}}));
    }

    page.message = message;
    page.message_tone = message_error ? TuiTone::Error : TuiTone::Modified;
    if (run_blocked && !runnable) {
        if (busy) {
            page.message = run->outputs_pending() ? community_messages().text("tui.scripts.outputs_blocked") : community_messages().text("tui.scripts.a_script_is_already_running_stop_it_before_starting");
            page.message_tone = TuiTone::Modified;
        } else {
            page.message = access.run ? community_messages().text("tui.scripts.execution_requires_a_ready_connection_matching_this_script_s") : community_messages().text("tui.scripts.runner_unavailable");
            page.message_tone = TuiTone::Error;
        }
    }
    page.shortcuts = {community_messages().text("tui.scripts.arrows_scroll_esc_back_unsaved_edits_are_retained")};
    page.primary.wrap = false;

    if (file_view) {
        page.primary.title = community_messages().text("tui.help.saved_scripts");
        page.primary.selectable = true;
        page.primary.double_click_opens = true;

        for (const auto& file : files) {
            string state;

            if (file == name + ".m1t") {
                state = text == saved ? community_messages().text("tui.scripts.loaded") : community_messages().text("tui.scripts.modified_buffer");
            }

            page.primary.lines.push_back(file + state);
        }

        page.secondary.title = community_messages().text("tui.scripts.script_context");
        page.secondary.lines = {
            files.empty() ? community_messages().text("tui.scripts.no_saved_scripts") : community_messages().text("tui.scripts.selected_file", {{"files_selected", files[selected]}}),
            (name.empty() ? community_messages().text("tui.scripts.working_buffer_untitled") : community_messages().text("tui.scripts.working_buffer_m1t", {{"name", name}})),
            (name.empty() ? community_messages().text("tui.scripts.buffer_not_saved") : (text == saved ? community_messages().text("tui.scripts.buffer_saved_snapshot") : community_messages().text("tui.scripts.buffer_modified_not_saved"))),
            community_messages().text("tui.scripts.format_m1t_experiment_script")
        };

        if (!files.empty()) {
            if (preview_name != files[selected]) {
                preview_name = files[selected];
                auto contents = read_script(access.directory / preview_name);
                preview_text = contents ? std::move(*contents) : "";
                preview_error = contents ? "" : contents.error();
            }

            if (!preview_error.empty()) {
                page.secondary.lines.push_back(preview_error);
            } else {
                page.secondary.lines.push_back(community_messages().text("tui.scripts.selected_file_preview_opening_does_not_execute"));
                const auto preview = wrap_terminal_lines(preview_text, MAXIMUM_PANEL_LINE_CHARACTERS);
                page.secondary.lines.insert(page.secondary.lines.end(), preview.begin(), preview.begin() + std::min(size_t{6}, preview.size()));
            }
        }

        if (!files.empty() && files[selected] == name + ".m1t" && text.starts_with('#')) {
            page.secondary.lines.push_back(community_messages().text("tui.scripts.buffer_note", {{"find_n", terminal_text(string_view(text).substr(1, text.find('\n') - 1), 160)}}));
        }

        page.resizable = !files.empty();
        page.stacked = columns < 110;
        page.primary_columns = columns * 45 / 100;
        page.shortcuts = {community_messages().text("tui.scripts.click_selects_double_click_enter_opens_opening_a_script")};

        if (files.empty()) {
            page.shortcuts.clear();
            page.primary.selectable = false;
            page.primary.double_click_opens = false;
            page.primary.lines = {community_messages().text("tui.scripts.no_saved_scripts_2"), community_messages().text("tui.scripts.no_script_content_open_a_saved_script_or_create")};
            page.primary.compact = true;
            page.secondary = {};
        } else {
            page.primary.selected = selected;
        }
    } else if (trace_view) {
        page.primary.title = community_messages().text("tui.scripts.execution_trace");

        const size_t width = std::max(columns, PANEL_BORDER_COLUMNS + 1) - PANEL_BORDER_COLUMNS;
        for (const auto& line : trace_lines(run)) {
            if (line.empty()) {
                page.primary.lines.emplace_back();
                continue;
            }

            const auto parts = wrap_terminal_lines(terminal_text(line, MAXIMUM_PANEL_LINE_CHARACTERS), width);
            page.primary.lines.insert(page.primary.lines.end(), parts.begin(), parts.end());
        }

        if (page.primary.lines.empty()) {
            page.primary.lines = {community_messages().text("tui.scripts.no_execution_trace_retained")};
        }

        const size_t count = page.primary.lines.size();
        const size_t visible = tui_panel_rows(page, rows);
        trace_offset = std::min(trace_offset, count > visible ? count - visible : 0);
        const size_t end = count - trace_offset;
        page.primary.offset = end > visible ? end - visible : 0;
    } else {
        if (editing) {
            page.primary.title = community_messages().text("tui.scripts.editing_script");
        } else {
            const string state = name.empty() ? community_messages().text("tui.scripts.not_saved") : text == saved ? community_messages().text("tui.scripts.saved_snapshot") : community_messages().text("tui.scripts.modified");
            page.primary.title = community_messages().text("tui.scripts.script_buffer", {{"state", state}});
        }

        render_buffer(page, columns);
    }

    if (file_view) {
        page.actions = {
            {community_messages().text("tui.scripts.enter_open_script"), '\r', !files.empty()},
            {community_messages().text("tui.scripts.n_new_script"), 'n', text == saved},
            {community_messages().text("tui.scripts.f_script_buffer"), 'f'},
            {community_messages().text("tui.scripts.s_save_buffer"), 's', text != saved},
            {community_messages().text("tui.scripts.t_last_run"), 't', run && run->run_id},
            {community_messages().text("tui.scripts.d_remove_file"), 'D', !files.empty()},
            {community_messages().text("tui.scripts.l_reload_buffer"), 'l', !name.empty() && text == saved},
            {community_messages().text("tui.scripts.y_copy_script"), 'y', !files.empty()}
        };
        std::erase_if(page.actions, [](const TuiAction& action) { return !action.enabled; });
    } else {
        page.actions = {
            {community_messages().text("tui.scripts.e_edit"), 'e'},
            {community_messages().text("tui.scripts.f_saved_scripts"), 'f'},
            {community_messages().text("tui.scripts.n_new_script"), 'n', text == saved},
            {trace_view ? community_messages().text("tui.scripts.t_script_buffer") : community_messages().text("tui.scripts.t_trace"), 't'}
        };

        if (access.stop && (!run || run->active())) {
            page.actions.push_back({community_messages().text("tui.scripts.x_cancel"), 'x'});
        }
    }

    if (!file_view && !trace_view) {
        const bool needs_save = text != saved || name.empty();
        page.actions.insert(page.actions.begin(), {needs_save ? community_messages().text("tui.scripts.r_save_and_run") : community_messages().text("tui.scripts.r_run"), static_cast<unsigned char>(needs_save ? 'R' : 'r'), runnable});
        page.actions.push_back({community_messages().text("tui.scripts.ctrl_s_save"), TERMINAL_KEY_SAVE});

        if (!name.empty()) {
            page.actions.push_back({community_messages().text("tui.scripts.s_save_as"), 's'});
        }

        if (text != saved) {
            page.actions.push_back({community_messages().text("tui.scripts.d_discard"), 'd'});
        } else if (!name.empty()) {
            page.actions.push_back({community_messages().text("tui.scripts.l_reload_file"), 'l'});
        }

        if ((!script && diagnostic_line(script.error())) || (run && run->failure_source_line && submitted_text == text)) {
            page.actions.push_back({community_messages().text("tui.scripts.g_error_position"), 'g'});
        }

        if (!text.empty()) {
            page.actions.push_back({community_messages().text("tui.scripts.y_copy_script"), 'y'});
        }
    }

    if (
        !file_view &&
        run &&
        (!changed || trace_view) &&
        (run->phase == ProgramPhase::Failed || run->phase == ProgramPhase::TimedOut || run->write_failed) &&
        !input_active()
    ) {
        page.secondary.title = community_messages().text("tui.scripts.last_run_error", {{"run_run_id", to_string(run->run_id)}});
        page.secondary.lines = wrap_terminal_lines(run->message + (run->write_error.empty() ? "" : community_messages().text("tui.scripts.summary", {{"run_write_error", run->write_error}})), 4096);

        for (const auto& line : page.secondary.lines) {
            page.secondary.styles.push_back({{0, line.size(), TuiTone::Error}});
        }

        page.stacked = trace_view || columns < 110;
    }

    if (removing || discarding) {
        page.shortcuts.clear();
    } else if (naming || binding_inputs) {
        page.shortcuts = {community_messages().text("tui.workspace.enter_apply_ctrl_u_clear_esc_cancel")};
    }

    if (removing) {
        page.prompt = community_messages().text("tui.scripts.remove_working_buffer_is_retained", {{"removing_file", removing_file}});
        page.actions = {{community_messages().text("tui.scripts.enter_remove_file"), '\r', true, false, true}, {community_messages().text("tui.scripts.esc_keep_file"), TERMINAL_KEY_ESCAPE}};
    } else if (binding_inputs) {
        page.prompt = tui_input_prompt(community_messages().text("tui.scripts.input_json"), input, name_cursor, columns);
        page.actions = {{community_messages().text("tui.scripts.enter_run"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    } else if (naming) {
        const auto label = pending_run ? community_messages().text("tui.scripts.save_and_run_as_without_m1t") : community_messages().text("tui.scripts.save_name_without_m1t");
        page.prompt = tui_input_prompt(label, input, name_cursor, columns);
        page.actions = {{pending_run ? community_messages().text("tui.scripts.enter_save_and_run") : community_messages().text("tui.scripts.enter_save"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    } else if (discarding) {
        page.prompt = community_messages().text("tui.scripts.discard_unsaved_edits_y_n");
        page.actions = {{community_messages().text("tui.scripts.y_discard"), 'y'}, {community_messages().text("tui.scripts.n_keep"), 'n'}};
    } else if (editing) {
        page.shortcuts = {community_messages().text("tui.scripts.ctrl_e_finish_ctrl_s_save_ctrl_g_save")};
        page.actions = {
            {community_messages().text("tui.scripts.ctrl_e_finish"), TERMINAL_KEY_FINISH},
            {community_messages().text("tui.scripts.ctrl_s_save"), TERMINAL_KEY_SAVE},
            {community_messages().text("tui.scripts.ctrl_g_save_and_run"), 7, runnable},
            {community_messages().text("tui.scripts.esc_finish"), TERMINAL_KEY_ESCAPE}
        };
    }

    return page;
}

void TuiScripts::render_buffer(TuiPage& page, size_t columns) {
    const auto position = tui_editor_panel(page.primary, text, cursor, columns, first_column, editing && !naming && !discarding);
    page.primary.title += " | " + community_messages().text("tui.scripts.line_column", {{"position_row", to_string(position.row + 1)}, {"position_column", to_string(position.column + 1)}});
    page.primary.styles.resize(page.primary.lines.size());

    for (size_t row = 0; row < page.primary.lines.size(); ++row) {
        const auto& line = page.primary.lines[row];
        const auto first = line.find_first_not_of(" \t");

        if (first == string::npos || first_column) {
            continue;
        }

        const auto end = line.find_first_of(" \t", first);
        auto& styles = page.primary.styles[row];
        styles.push_back({first, (end == string::npos ? line.size() : end) - first, TuiTone::Type});

        for (auto offset = end; offset < line.size();) {
            if (line[offset] == '"') {
                const auto start = offset++;

                while (offset < line.size()) {
                    const char c = line[offset++];

                    if (c == '"') {
                        break;
                    }

                    if (c == '\\' && offset < line.size()) {
                        ++offset;
                    }
                }

                styles.push_back({start, offset - start, TuiTone::Value});
                continue;
            }

            const auto start = offset;
            offset = line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789", start);

            if (start == offset) {
                ++offset;
                continue;
            }

            const auto token = string_view(line).substr(start, offset - start);

            if (token == "each" || token == "in" || token == "and" || token == "or" || token == "not" ||
                token == "limit" || token == "as" || token == "using") {
                styles.push_back({start, token.size(), TuiTone::Type});
            } else if (token == "true" || token == "false" || (token.front() >= '0' && token.front() <= '9')) {
                styles.push_back({start, token.size(), TuiTone::Value});
            } else if (offset < line.size() && line[offset] == '(') {
                styles.push_back({start, token.size(), TuiTone::Field});
            }
        }
    }

    const auto& checked = analyze();
    const auto error_line = checked ? 0 : diagnostic_line(checked.error());

    if (error_line && error_line <= page.primary.lines.size()) {
        page.primary.styles[error_line - 1].push_back({0, page.primary.lines[error_line - 1].size(), TuiTone::Error});
    }

    if (first_column) {
        page.primary.title += community_messages().text("tui.documenteditor.view_from_column", {{"first_column", to_string(first_column + 1)}});
    }
}

}
