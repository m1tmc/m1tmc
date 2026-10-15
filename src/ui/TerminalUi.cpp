#include "ui/TerminalUi.hpp"
#include "ui/TuiModel.hpp"
#include "ui/TerminalLog.hpp"
#include "ui/TuiWorkspace.hpp"
#include "ui/TuiConnection.hpp"

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <streambuf>
#include <system_error>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <utility>

namespace m1tmc {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::posix::stream_descriptor;
using boost::asio::steady_timer;
using boost::system::error_code;
using std::array;
using std::cerr;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::cout;
using std::enable_shared_from_this;
using std::make_shared;
using std::make_unique;
using std::move;
using std::optional;
using std::size_t;
using std::streambuf;
using std::string;
using std::string_view;
using std::to_string;
using std::unique_ptr;

namespace {

constexpr auto ESCAPE_SEQUENCE_TIMEOUT = milliseconds(150);
constexpr auto WORKSPACE_REFRESH_INTERVAL = milliseconds(250);
constexpr auto TERMINAL_REDRAW_INTERVAL = milliseconds(50);
constexpr size_t MAXIMUM_ESCAPE_SEQUENCE_BYTES = 16;

void assign_duplicate(stream_descriptor& stream, int source) {
    const int descriptor = dup(source);
    if (descriptor < 0) {
        throw std::system_error(errno, std::generic_category(), "Could not duplicate terminal descriptor");
    }
    error_code error;
    stream.assign(descriptor, error);
    if (error) {
        ::close(descriptor);
        throw boost::system::system_error(error);
    }
}

}

struct TerminalUi::State : enable_shared_from_this<State> {
    State(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts,
        StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts)
        : context(context), input(context), output(context), timer(context),
          sessions(move(sessions)), history(move(history)), drafts(move(drafts)), status(move(status)), interception(move(interception)), scripts(move(scripts)) {
        reset_workspaces();
    }

    void reset_workspaces() {
        workspace = make_unique<TuiWorkspace>(sessions, history, drafts, status, interception, scripts, logs);
        workspace->set_preferences_file(default_tui_preferences_path());
        workspace_refresh = {};
        workspace->set_entities(entities);
        workspace->set_fingerprint(fingerprints);
        workspace->set_mutations(mutations, script_directory);
    }

    ~State() {
        stop();
    }

    void read_terminal_settings() {
        if (tcgetattr(STDIN_FILENO, &original) != 0) {
            throw std::system_error(errno, std::generic_category(), "Could not read terminal settings");
        }
        input_flags = fcntl(STDIN_FILENO, F_GETFL);
        output_flags = fcntl(STDOUT_FILENO, F_GETFL);
        if (input_flags < 0 || output_flags < 0) {
            throw std::system_error(errno, std::generic_category(), "Could not read terminal flags");
        }
    }

    void configure_terminal_input() {
        auto settings = original;
        settings.c_lflag &= ~(ICANON | ECHO | IEXTEN | ISIG);
        settings.c_iflag &= ~(IXON | ICRNL | INLCR | IGNCR | ISTRIP);
        settings.c_cc[VMIN] = 1;
        settings.c_cc[VTIME] = 0;
        settings.c_cc[VSUSP] = _POSIX_VDISABLE;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &settings) != 0) {
            throw std::system_error(errno, std::generic_category(), "Could not configure terminal input");
        }
        configured = true;
    }

    void initialize() {
        if (!TerminalUi::supported()) {
            throw std::runtime_error("TUI requires interactive stdin/stdout and TERM other than dumb");
        }
        read_terminal_settings();
        assign_duplicate(input, STDIN_FILENO);
        assign_duplicate(output, STDOUT_FILENO);
        configure_terminal_input();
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
        error_code ignored;
        input.close(ignored);
        output.close(ignored);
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
        if (configured) {
            tcsetattr(STDIN_FILENO, TCSANOW, &original);
            fcntl(STDIN_FILENO, F_SETFL, input_flags);
            fcntl(STDOUT_FILENO, F_SETFL, output_flags);
        }
        if (entered) {
            constexpr string_view restore = "\x1b[?1003l\x1b[?1006l\x1b[?2004l\x1b[0m\x1b[0 q\x1b[?25h\x1b[?1049l";
            const auto ignored_write = ::write(STDOUT_FILENO, restore.data(), restore.size());
            static_cast<void>(ignored_write);
        }
        workspace.reset();
        connection.reset();
        view = {};
    }

    void read() {
        input.async_read_some(buffer(keys), [self = shared_from_this()](const error_code& error, size_t count) {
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

    void dispatch_escape() {
        if (escape_sequence == "\x1b[200~") {
            pasting = true;
        } else if (escape_sequence == "\x1b[201~") {
            pasting = false;
        } else if (!pasting && connection && escape_sequence == "\x1b[21~") {
            if (workspace) {
                workspace->cancel_drag();
            }
            connection->home();
        } else if (!pasting && connection && escape_sequence == "\x1b[23~") {
            if (workspace) {
                workspace->cancel_drag();
            }
            connection->configure();
        } else if (!pasting && connection && escape_sequence == "\x1b[24~") {
            if (workspace) {
                workspace->cancel_drag();
            }
            connection->stop();
        } else if (!pasting && escape_sequence.starts_with("\x1b[<")) {
            if (connection) {
                connection->escape(escape_sequence);
                if (connection->workspace_visible()) {
                    workspace->mouse(escape_sequence, TuiConnection::NAVIGATION_ROWS);
                } else if (workspace) {
                    workspace->cancel_drag();
                }
            } else if (view.escape) {
                view.escape(escape_sequence);
            } else if (workspace) {
                workspace->mouse(escape_sequence);
            }
        } else if (!pasting && connection && !connection->workspace_visible()) {
            connection->escape(escape_sequence);
        } else if (!pasting && view.escape) {
            view.escape(escape_sequence);
        } else if (!pasting && view.render) {
            if (escape_sequence == "\x1b[A" || escape_sequence == "\x1bOA") {
                navigate(-1);
            } else if (escape_sequence == "\x1b[B" || escape_sequence == "\x1bOB") {
                navigate(1);
            } else if (escape_sequence == "\x1b[5~") {
                navigate(-TERMINAL_PAGE_STEP);
            } else if (escape_sequence == "\x1b[6~") {
                navigate(TERMINAL_PAGE_STEP);
            }
        } else if (!pasting && workspace) {
            workspace->escape(escape_sequence);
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
                context.stop();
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
                context.stop();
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

    bool write_frame() {
        winsize size{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
            context.stop();
            return false;
        }
        const bool entering = !entered;
        optional<TuiTextCursor> caret;
        string contents = "\x1b[H";
        if (!entered) {
            contents = "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[?1003h\x1b[?1006h\x1b[H\x1b[2J";
            entered = true;
        }
        const size_t columns = size.ws_col > 0 ? size.ws_col - 1 : 0;
        if (connection && !connection->workspace_visible()) {
            contents += connection->render(columns, size.ws_row);
        } else if (view.render) {
            contents += view.render(size.ws_col, size.ws_row);
        } else {
            const size_t top_rows = connection ? TuiConnection::NAVIGATION_ROWS : 0;
            if (connection) {
                contents += connection->render_navigation(columns) + "\r\n";
            }
            const auto workspace_frame = workspace->render(size.ws_col, size.ws_row, top_rows);
            if (size.ws_row < MINIMUM_WORKSPACE_ROWS || size.ws_col < MINIMUM_TERMINAL_COLUMNS) {
                contents += "Workbench needs at least 80 columns x 24 rows.\r\nResize the terminal or press F10 for Home.";
            } else {
                contents += workspace_frame;
                caret = workspace->caret();
                if (caret) {
                    caret->row += top_rows;
                }
            }
        }
        contents += "\x1b[0m\x1b[J";
        if (!entering && contents == last_frame && caret == last_caret && size.ws_col == last_columns && size.ws_row == last_rows) {
            return true;
        }
        const bool hide_caret = last_caret.has_value() && !caret;
        last_frame = contents;
        last_caret = caret;
        last_columns = size.ws_col;
        last_rows = size.ws_row;
        contents.insert(0, "\x1b[?25l");
        if (caret) {
            contents += "\x1b[5 q\x1b[" + to_string(caret->row + 1) + ';' + to_string(caret->column + 1) + "H\x1b[?25h";
        } else if (hide_caret) {
            contents += "\x1b[0 q";
        }
        auto frame = make_shared<string>(move(contents));
        writing = true;
        async_write(output, buffer(*frame), [self = shared_from_this(), frame](const error_code& error, size_t) {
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
            connection->refresh();
            if (connection->quit_requested()) {
                context.stop();
                return;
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

    TerminalView view;
    io_context& context;
    stream_descriptor input;
    stream_descriptor output;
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
    MutationWorkspaceAccess mutations;
    std::filesystem::path script_directory;
    unique_ptr<TuiWorkspace> workspace;
    unique_ptr<TuiConnection> connection;
    steady_clock::time_point workspace_refresh{};
    bool pasting = false;
    string paste_sequence;
    streambuf* previous_output = nullptr;
    streambuf* previous_error = nullptr;
    termios original{};
    int input_flags = -1;
    int output_flags = -1;
    array<char, 256> keys{};
    string escape_sequence;
    steady_clock::time_point escape_deadline{};
    bool configured = false;
    bool entered = false;
    bool stopped = false;
    bool writing = false;
    string last_frame;
    optional<TuiTextCursor> last_caret;
    size_t last_columns = 0;
    size_t last_rows = 0;
};

bool TerminalUi::supported() {
    const char* terminal = std::getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && string_view(terminal) != "dumb";
}

TerminalUi::TerminalUi(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts,
    StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, ProxyConnectionAccess connection)
    : state(make_shared<State>(context, move(sessions), move(history), move(drafts), move(status), move(interception), move(scripts))) {
    if (connection.start) {
        state->connection = make_unique<TuiConnection>(move(connection));
    }
    state->initialize();
}

TerminalUi::TerminalUi(io_context& context, TerminalView view)
    : state(make_shared<State>(context, SessionReader{}, HistorySnapshotReader{}, DraftWorkspaceAccess{}, StatusReader{}, InterceptionWorkspaceAccess{}, ScriptWorkspaceAccess{})) {
    state->view = move(view);
    state->initialize();
}

TerminalUi::~TerminalUi() {
    stop();
}

void TerminalUi::start() {
    state->read();
    state->tick();
}

void TerminalUi::set_entity_workspace(EntityWorkspaceAccess access) {
    state->entities = access;
    if (state->workspace) {
        state->workspace->set_entities(move(access));
    }
}

void TerminalUi::set_fingerprint_workspace(FingerprintWorkspaceAccess access) {
    state->fingerprints = access;
    if (state->workspace) {
        state->workspace->set_fingerprint(move(access));
    }
}

void TerminalUi::set_mutation_workspace(MutationWorkspaceAccess access, std::filesystem::path script_directory) {
    state->mutations = access;
    state->script_directory = script_directory;
    if (state->workspace) {
        state->workspace->set_mutations(move(access), move(script_directory));
    }
}

void TerminalUi::stop() {
    state->stop();
}

void TerminalUi::reset_workspaces() {
    if (!state->stopped) {
        state->reset_workspaces();
    }
}

}
