#include "ui/TerminalUi.hpp"
#include "ui/TerminalLog.hpp"
#include "ui/TuiWorkspace.hpp"

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <streambuf>
#include <stdexcept>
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
using std::cout;
using std::enable_shared_from_this;
using std::make_shared;
using std::make_unique;
using std::move;
using std::size_t;
using std::streambuf;
using std::streamsize;
using std::string;
using std::string_view;
using std::unique_ptr;
using std::vector;

namespace {

void assign_duplicate(stream_descriptor& stream, int source) {
    const int descriptor = dup(source);
    if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "Could not duplicate terminal descriptor");
    error_code error;
    stream.assign(descriptor, error);
    if (error) {
        ::close(descriptor);
        throw boost::system::system_error(error);
    }
}

}

struct TerminalUi::State : enable_shared_from_this<State> {
    State(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts) : context(context), input(context), output(context), timer(context), workspace(make_unique<TuiWorkspace>(move(sessions), move(history), move(drafts), move(status), move(interception), move(scripts), logs)) {}

    ~State() {
        stop();
    }

    void initialize() {
        if (!TerminalUi::supported()) throw std::runtime_error("TUI requires interactive stdin/stdout and TERM other than dumb");
        if (tcgetattr(STDIN_FILENO, &original) != 0) throw std::system_error(errno, std::generic_category(), "Could not read terminal settings");
        input_flags = fcntl(STDIN_FILENO, F_GETFL);
        output_flags = fcntl(STDOUT_FILENO, F_GETFL);
        if (input_flags < 0 || output_flags < 0) throw std::system_error(errno, std::generic_category(), "Could not read terminal flags");
        assign_duplicate(input, STDIN_FILENO);
        assign_duplicate(output, STDOUT_FILENO);
        auto settings = original;
        settings.c_lflag &= ~(ICANON | ECHO | IEXTEN);
        settings.c_iflag &= ~(IXON | ICRNL);
        settings.c_cc[VMIN] = 1;
        settings.c_cc[VTIME] = 0;
        settings.c_cc[VSUSP] = _POSIX_VDISABLE;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &settings) != 0) throw std::system_error(errno, std::generic_category(), "Could not configure terminal input");
        configured = true;
        cout.flush();
        cerr.flush();
        previous_output = cout.rdbuf(&logs);
        previous_error = cerr.rdbuf(&logs);
    }

    void stop() {
        if (stopped) return;
        stopped = true;
        error_code ignored;
        input.close(ignored);
        output.close(ignored);
        try { timer.cancel(); } catch (const boost::system::system_error&) {}
        if (previous_output) cout.rdbuf(previous_output);
        if (previous_error) cerr.rdbuf(previous_error);
        if (configured) {
            tcsetattr(STDIN_FILENO, TCSANOW, &original);
            fcntl(STDIN_FILENO, F_SETFL, input_flags);
            fcntl(STDOUT_FILENO, F_SETFL, output_flags);
        }
        if (entered) {
            constexpr string_view restore = "\x1b[?2004l\x1b[0m\x1b[?25h\x1b[?1049l";
            const auto ignored_write = ::write(STDOUT_FILENO, restore.data(), restore.size());
            static_cast<void>(ignored_write);
        }
        workspace.reset();
        view = {};
    }

    void read() {
        input.async_read_some(buffer(keys), [self = shared_from_this()](const error_code& error, size_t count) {
            if (self->stopped) return;
            if (error) {
                self->context.stop();
                return;
            }
            for (size_t index = 0; index < count; ++index) self->key(static_cast<unsigned char>(self->keys[index]));
            self->read();
        });
    }

    void back() {
        if (view.back) view.back();
        else if (workspace) workspace->back();
    }

    void navigate(int offset) {
        if (view.navigate) view.navigate(offset);
        else if (workspace) workspace->navigate(offset);
    }

    void key(unsigned char value) {
        if (!escape.empty()) {
            if (escape.size() == 1 && value == 27) {
                if (!pasting) back();
                escape_deadline = std::chrono::steady_clock::now() + milliseconds(150);
                return;
            }
            escape.push_back(static_cast<char>(value));
            if (escape.size() == 2 && (value == '[' || value == 'O')) return;
            if (escape.size() >= 3 && value >= 0x40 && value <= 0x7e) {
                if (escape == "\x1b[200~") pasting = true;
                else if (escape == "\x1b[201~") pasting = false;
                else if (!pasting && view.escape) view.escape(escape);
                else if (!pasting && view.render) {
                    if (escape == "\x1b[A" || escape == "\x1bOA") navigate(-1);
                    else if (escape == "\x1b[B" || escape == "\x1bOB") navigate(1);
                    else if (escape == "\x1b[5~") navigate(-10);
                    else if (escape == "\x1b[6~") navigate(10);
                }
                else if (!pasting && workspace) workspace->escape(escape);
                escape.clear();
            } else if (escape.size() == 2 || escape.size() > 16) {
                if (!pasting) back();
                escape.clear();
            }
            return;
        }
        if (value == 27) {
            escape = "\x1b";
            escape_deadline = std::chrono::steady_clock::now() + milliseconds(150);
            return;
        }
        if (pasting) {
            if (view.paste) view.paste(value);
            else if (workspace) workspace->paste(value);
            return;
        }
        const bool quit = view.key ? view.key(value) : workspace && workspace->key(value);
        if (quit) context.stop();
    }

    void tick() {
        if (stopped) return;
        if (!escape.empty() && std::chrono::steady_clock::now() >= escape_deadline) {
            if (escape == "\x1b" && !pasting) back();
            escape.clear();
        }
        if (!view.render && workspace) workspace->refresh();
        if (!writing) {
            winsize size{};
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
                context.stop();
                return;
            }
            const auto lines = view.render ? view.render(size.ws_col, size.ws_row) : workspace->render(size.ws_col, size.ws_row);
            auto frame = make_shared<string>(entered ? "\x1b[H" : "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[H\x1b[2J");
            entered = true;
            const size_t width = size.ws_col > 0 ? size.ws_col - 1 : 0;
            for (size_t index = 0; index < lines.size() && index < size.ws_row; ++index) {
                if (index != 0) *frame += "\r\n";
                const auto line = terminal_text(lines[index], width);
                if (!view.render && index < 2) *frame += "\x1b[1;36m";
                else if (!view.render && index == 2) *frame += "\x1b[1m";
                else if (line.starts_with("> ")) *frame += "\x1b[7m";
                *frame += line + "\x1b[0m\x1b[K";
            }
            *frame += "\x1b[J";
            writing = true;
            async_write(output, buffer(*frame), [self = shared_from_this(), frame](const error_code& error, size_t) {
                self->writing = false;
                if (error && !self->stopped) self->context.stop();
            });
        }
        timer.expires_after(milliseconds(250));
        timer.async_wait([self = shared_from_this()](const error_code& error) {
            if (!error && !self->stopped) self->tick();
        });
    }

    TerminalView view;
    io_context& context;
    stream_descriptor input;
    stream_descriptor output;
    steady_timer timer;
    TerminalLog logs;
    unique_ptr<TuiWorkspace> workspace;
    bool pasting = false;
    streambuf* previous_output = nullptr;
    streambuf* previous_error = nullptr;
    termios original{};
    int input_flags = -1;
    int output_flags = -1;
    array<char, 256> keys{};
    string escape;
    std::chrono::steady_clock::time_point escape_deadline{};
    bool configured = false;
    bool entered = false;
    bool stopped = false;
    bool writing = false;
};

bool TerminalUi::supported() {
    const char* terminal = std::getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && string_view(terminal) != "dumb";
}

TerminalUi::TerminalUi(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts) : state(make_shared<State>(context, move(sessions), move(history), move(drafts), move(status), move(interception), move(scripts))) {
    state->initialize();
}

TerminalUi::TerminalUi(io_context& context, TerminalView view) : state(make_shared<State>(context, SessionReader{}, HistorySnapshotReader{}, DraftWorkspaceAccess{}, StatusReader{}, InterceptionWorkspaceAccess{}, ScriptWorkspaceAccess{})) {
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
    if (state->workspace) state->workspace->set_entities(move(access));
}

void TerminalUi::set_fingerprint_workspace(FingerprintWorkspaceAccess access) {
    if (state->workspace) state->workspace->set_fingerprint(move(access));
}

void TerminalUi::set_mutation_workspace(MutationWorkspaceAccess access, std::filesystem::path script_directory) {
    if (state->workspace) state->workspace->set_mutations(move(access), move(script_directory));
}

void TerminalUi::stop() {
    state->stop();
}

}
