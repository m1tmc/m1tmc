// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalUi.hpp"

#include "ui/localization/Localization.hpp"

#include "ui/terminal/TerminalIo.hpp"
#include "ui/terminal/TerminalLog.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/TuiWorkspace.hpp"
#include "ui/workspaces/TuiConnection.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <chrono>
#include <iostream>
#include <streambuf>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::steady_timer;
using boost::system::error_code;
using std::array;
using std::cerr;
using std::cout;
using std::enable_shared_from_this;
using std::make_shared;
using std::make_unique;
using std::optional;
using std::size_t;
using std::streambuf;
using std::string;
using std::string_view;
using std::to_string;
using std::unique_ptr;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

constexpr auto ESCAPE_SEQUENCE_TIMEOUT = milliseconds(150);
constexpr auto WORKSPACE_REFRESH_INTERVAL = milliseconds(250);
constexpr auto TERMINAL_REDRAW_INTERVAL = milliseconds(50);
constexpr size_t MAXIMUM_ESCAPE_SEQUENCE_BYTES = 16;

}

struct TerminalUi::State : enable_shared_from_this<State> {
    State(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts)
        : context(context),
          terminal(context),
          timer(context),
          sessions(std::move(sessions)),
          history(std::move(history)),
          drafts(std::move(drafts)),
          status(std::move(status)),
          interception(std::move(interception)),
          scripts(std::move(scripts)) {
        reset_workspaces();
    }

    ~State() {
        stop();
    }

    void initialize() {
        terminal.initialize();

        cout.flush();
        cerr.flush();

        previous_output = cout.rdbuf(&logs);
        previous_error = cerr.rdbuf(&logs);
    }

    void stop() {
        if (stopped) {
            return;
        }

        stopped = true;

        try {
            timer.cancel();
        } catch (const boost::system::system_error&) {
        }

        if (previous_output) {
            cout.rdbuf(previous_output);
        }
        if (previous_error) {
            cerr.rdbuf(previous_error);
        }

        constexpr string_view restore = "\x1b[?1003l\x1b[?1006l\x1b[?2004l\x1b[0m\x1b[0 q\x1b[?25h\x1b[?1049l";
        terminal.stop(entered ? restore : string_view{});

        workspace.reset();
        connection.reset();
        view = {};
    }

    void reset_workspaces() {
        if (workspace) {
            workspace->reset_connection();
        } else {
            workspace = make_unique<TuiWorkspace>(sessions, history, drafts, status, interception, scripts, logs);
            workspace->set_preferences_file(default_tui_preferences_path());
        }

        workspace_refresh = {};
        workspace->set_entities(entities);
        workspace->set_fingerprint(fingerprints);
        workspace->set_packet_testing(packet_testing, script_directory);
    }

    void read() {
        terminal.async_read(keys, [self = shared_from_this()](const error_code& error, size_t count) {
            if (self->stopped) {
                return;
            }

            if (error) {
                self->context.stop();
                return;
            }

            for (size_t index = 0; index < count; ++index) {
                self->key(static_cast<unsigned char>(self->keys[index]));
            }

            self->read();
        });
    }

    void request_quit() {
        if (workspace->can_quit()) {
            context.stop();
        } else if (connection) {
            connection->resume_workbench();
        }
    }

    void key(unsigned char value) {
        if (pasting) {
            paste_byte(value);
            return;
        }

        if (!escape_sequence.empty()) {
            read_escape_byte(value);
            return;
        }

        if (value == TERMINAL_KEY_ESCAPE) {
            escape_sequence = "\x1b";
            escape_deadline = steady_clock::now() + ESCAPE_SEQUENCE_TIMEOUT;
            return;
        }

        if (value == TERMINAL_KEY_INTERRUPT) {
            context.stop();
            return;
        }

        if (connection && !connection->workspace_visible()) {
            if (connection->key(value)) {
                request_quit();
            }

            return;
        }

        bool quit = false;

        if (view.key) {
            quit = view.key(value);
        } else if (workspace) {
            quit = workspace->key(value);
        }

        if (quit) {
            if (connection && value != TERMINAL_KEY_QUIT) {
                connection->stop();
            } else {
                request_quit();
            }
        }
    }

    void read_escape_byte(unsigned char value) {
        if (escape_sequence.size() == 1 && value == TERMINAL_KEY_ESCAPE) {
            if (!pasting) {
                back();
            }

            escape_deadline = steady_clock::now() + ESCAPE_SEQUENCE_TIMEOUT;
            return;
        }

        escape_sequence.push_back(static_cast<char>(value));

        if (escape_sequence.size() == 2 && (value == '[' || value == 'O')) {
            return;
        }

        const bool complete = escape_sequence.size() >= 3 && value >= 0x40 && value <= 0x7e;

        if (complete) {
            dispatch_escape();
            escape_sequence.clear();
        } else if (escape_sequence.size() == 2 || escape_sequence.size() > MAXIMUM_ESCAPE_SEQUENCE_BYTES) {
            if (!pasting) {
                back();
            }

            escape_sequence.clear();
        }
    }

    void dispatch_escape() {
        if (escape_sequence == "\x1b[200~") {
            pasting = true;
            return;
        }

        if (escape_sequence == "\x1b[201~") {
            pasting = false;
            return;
        }

        if (pasting) {
            return;
        }

        const bool home_key = escape_sequence == "\x1b[21~";
        const bool settings_key = escape_sequence == "\x1b[23~";
        const bool stop_key = escape_sequence == "\x1b[24~";

        if (connection && (home_key || settings_key || stop_key)) {
            if (connection->workspace_visible() && workspace && workspace->editing_script()) {
                workspace->escape(escape_sequence);
                return;
            }

            if (workspace) {
                workspace->suspend();
            }

            if (home_key) {
                connection->home();
            } else if (settings_key) {
                connection->configure();
            } else {
                connection->stop();
            }
        } else if (escape_sequence.starts_with("\x1b[<")) {
            if (connection) {
                connection->escape(escape_sequence);

                if (connection->workspace_visible()) {
                    workspace->mouse(escape_sequence, TuiConnection::NAVIGATION_ROWS);
                } else if (workspace) {
                    workspace->suspend();
                }
            } else if (view.escape) {
                view.escape(escape_sequence);
            } else if (workspace) {
                workspace->mouse(escape_sequence);
            }
        } else if (connection && !connection->workspace_visible()) {
            connection->escape(escape_sequence);
        } else if (view.escape) {
            view.escape(escape_sequence);
        } else if (view.render) {
            if (const auto step = terminal_vertical_step(escape_sequence)) {
                navigate(*step);
            }
        } else if (workspace) {
            workspace->escape(escape_sequence);
        }
    }

    void back() {
        if (connection && !connection->workspace_visible()) {
            connection->key(TERMINAL_KEY_ESCAPE);
        } else if (view.back) {
            view.back();
        } else if (workspace) {
            workspace->back();
        }
    }

    void navigate(int offset) {
        if (view.navigate) {
            view.navigate(offset);
        } else if (workspace) {
            workspace->navigate(offset);
        }
    }

    void paste_byte(unsigned char value) {
        constexpr string_view END_PASTE = "\x1b[201~";

        paste_sequence.push_back(static_cast<char>(value));

        while (!END_PASTE.starts_with(paste_sequence)) {
            paste_character(static_cast<unsigned char>(paste_sequence.front()));
            paste_sequence.erase(0, 1);
        }

        if (paste_sequence == END_PASTE) {
            paste_sequence.clear();
            pasting = false;

            if (workspace && (!connection || connection->workspace_visible())) {
                workspace->finish_paste();
            }
        }
    }

    void paste_character(unsigned char value) {
        if (connection && !connection->workspace_visible()) {
            connection->paste(value);
        } else if (view.paste) {
            view.paste(value);
        } else if (workspace) {
            workspace->paste(value);
        }
    }

    void expire_escape() {
        if (escape_sequence.empty() || steady_clock::now() < escape_deadline) {
            return;
        }

        if (escape_sequence == "\x1b" && !pasting) {
            back();
        }

        escape_sequence.clear();
    }

    void tick() {
        if (stopped) {
            return;
        }

        if (view.closed && view.closed()) {
            context.stop();
            return;
        }

        expire_escape();

        if (connection) {
            const auto active = sessions ? sessions() : std::vector<SessionSnapshot>{};
            const auto selected = workspace ? workspace->selected_session() : optional<std::uint64_t>{};
            optional<SessionSnapshot> selected_session;

            for (const auto& session : active) {
                if (selected == session.number) {
                    selected_session = session;
                    break;
                }
            }

            if (!selected_session && active.size() == 1) {
                selected_session = active.front();
            }

            connection->refresh(std::move(selected_session), active.size());

            if (connection->quit_requested()) {
                request_quit();
                if (context.stopped()) {
                    return;
                }
            }
        }

        const auto now = steady_clock::now();
        const bool workspace_visible = !connection || connection->workspace_visible();
        const bool refresh_due = now - workspace_refresh >= WORKSPACE_REFRESH_INTERVAL;

        if (!view.render && workspace && workspace_visible && refresh_due) {
            workspace->refresh();
            workspace_refresh = now;
        }

        if (!writing && !write_frame()) {
            return;
        }

        schedule_tick();
    }

    bool write_frame(string_view progress = {}) {
        const auto dimensions = terminal.dimensions();

        if (!dimensions) {
            context.stop();
            return false;
        }

        const auto size = *dimensions;
        const bool entering = !entered;
        optional<TuiTextCursor> caret;
        string contents = "\x1b[H";

        if (!entered) {
            contents = "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[?1003h\x1b[?1006h\x1b[H\x1b[2J";
            entered = true;
        }

        const size_t columns = size.columns > 0 ? size.columns - 1 : 0;

        if (!progress.empty()) {
            contents += terminal_text(progress, columns);
        } else if (connection && !connection->workspace_visible()) {
            contents += connection->render(columns, size.rows);
        } else if (view.render) {
            contents += view.render(size.columns, size.rows);
        } else {
            const size_t top_rows = connection ? TuiConnection::NAVIGATION_ROWS : 0;

            if (connection) {
                contents += connection->render_navigation(columns) + "\r\n";
            }

            const auto workspace_frame = workspace->render(size.columns, size.rows, top_rows);

            if (size.rows < MINIMUM_WORKSPACE_ROWS || size.columns < MINIMUM_TERMINAL_COLUMNS) {
                contents += community_messages().text("tui.terminalui.workbench_needs_at_least_80_columns_x_24_rows");
            } else {
                contents += workspace_frame;
                caret = workspace->caret();

                if (caret) {
                    caret->row += top_rows;
                }
            }
        }

        contents += "\x1b[0m\x1b[J";

        if (
            !entering &&
            contents == last_frame &&
            caret == last_caret &&
            size.columns == last_columns &&
            size.rows == last_rows
        ) {
            return true;
        }

        const bool resized = !entering && (size.columns != last_columns || size.rows != last_rows);
        const bool hide_caret = last_caret.has_value() && !caret;
        last_frame = contents;
        last_caret = caret;
        last_columns = size.columns;
        last_rows = size.rows;

        contents.insert(0, resized ? "\x1b[?25l\x1b[2J" : "\x1b[?25l");

        if (caret) {
            contents += "\x1b[5 q\x1b[" + to_string(caret->row + 1) + ';' + to_string(caret->column + 1) + "H\x1b[?25h";
        } else if (hide_caret) {
            contents += "\x1b[0 q";
        }

        auto frame = make_shared<string>(std::move(contents));
        writing = true;
        terminal.async_write(frame, [self = shared_from_this()](const error_code& error) {
            self->writing = false;

            if (error && !self->stopped) {
                self->context.stop();
            }
        });

        return true;
    }

    void schedule_tick() {
        timer.expires_after(TERMINAL_REDRAW_INTERVAL);
        timer.async_wait([self = shared_from_this()](const error_code& error) {
            if (!error && !self->stopped) {
                self->tick();
            }
        });
    }

    TerminalView view;
    io_context& context;
    TerminalIo terminal;
    steady_timer timer;
    TerminalLog logs;

    SessionReader sessions;
    HistorySnapshotReader history;
    DraftWorkspaceAccess drafts;
    StatusReader status;
    InterceptionWorkspaceAccess interception;
    ScriptWorkspaceAccess scripts;

    EntityWorkspaceAccess entities;
    FingerprintWorkspaceAccess fingerprints;
    PacketVariationWorkspaceAccess packet_testing;
    std::filesystem::path script_directory;
    unique_ptr<TuiWorkspace> workspace;
    unique_ptr<TuiConnection> connection;
    steady_clock::time_point workspace_refresh{};

    bool pasting = false;
    string paste_sequence;

    streambuf* previous_output = nullptr;
    streambuf* previous_error = nullptr;

    array<char, 256> keys{};
    string escape_sequence;
    steady_clock::time_point escape_deadline{};

    bool entered = false;
    bool stopped = false;
    bool writing = false;

    string last_frame;
    optional<TuiTextCursor> last_caret;
    size_t last_columns = 0;
    size_t last_rows = 0;
};

TerminalUi::TerminalUi(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, ProxyConnectionAccess connection)
    : state(make_shared<State>(context, std::move(sessions), std::move(history), std::move(drafts), std::move(status), std::move(interception), std::move(scripts))) {
    if (connection.start) {
        TuiPreferencesAccess preferences;
        preferences.read = [owner = state.get()] { return owner->workspace->preferences_access().read(); };
        preferences.save = [owner = state.get()](const TuiPreferences& updated) {
            return owner->workspace->preferences_access().save(updated);
        };
        preferences.file = default_tui_preferences_path();

        state->connection = make_unique<TuiConnection>(std::move(connection), std::move(preferences), [owner = state.get()] {
            owner->workspace->open_scripts();
        });
    }

    state->initialize();
}

TerminalUi::TerminalUi(io_context& context, TerminalView view)
    : state(make_shared<State>(context, SessionReader{}, HistorySnapshotReader{}, DraftWorkspaceAccess{}, StatusReader{}, InterceptionWorkspaceAccess{}, ScriptWorkspaceAccess{})) {
    state->view = std::move(view);
    state->initialize();
}

TerminalUi::~TerminalUi() {
    stop();
}

bool TerminalUi::supported() {
    return TerminalIo::supported();
}

void TerminalUi::start() {
    state->read();
    state->tick();
}

void TerminalUi::stop() {
    state->stop();
}

void TerminalUi::show_progress(string_view message) {
    if (!state->stopped && !state->writing) {
        state->write_frame(message);
    }
}

void TerminalUi::set_entity_workspace(EntityWorkspaceAccess access) {
    state->entities = access;

    if (state->workspace) {
        state->workspace->set_entities(std::move(access));
    }
}

void TerminalUi::set_fingerprint_workspace(FingerprintWorkspaceAccess access) {
    state->fingerprints = access;

    if (state->workspace) {
        state->workspace->set_fingerprint(std::move(access));
    }
}

void TerminalUi::set_packet_testing(PacketVariationWorkspaceAccess access, std::filesystem::path script_directory) {
    state->packet_testing = access;
    state->script_directory = script_directory;

    if (state->workspace) {
        state->workspace->set_packet_testing(std::move(access), std::move(script_directory));
    }
}

void TerminalUi::reset_workspaces() {
    if (!state->stopped) {
        state->reset_workspaces();
    }
}

}
