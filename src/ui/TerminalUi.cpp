#include "ui/TerminalUi.hpp"

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <iostream>
#include <mutex>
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
using std::lock_guard;
using std::make_shared;
using std::move;
using std::size_t;
using std::streambuf;
using std::streamsize;
using std::string;
using std::string_view;
using std::vector;

namespace {

class TerminalLog : public streambuf {
public:
    vector<string> recent() {
        lock_guard lock(mutex);
        vector<string> result;
        const size_t first = lines.size() > 3 ? lines.size() - 3 : 0;
        for (size_t index = first; index < lines.size(); ++index) result.push_back(lines[index]);
        if (!pending.empty()) result.push_back(pending);
        return result;
    }

protected:
    streamsize xsputn(const char* text, streamsize count) override {
        lock_guard lock(mutex);
        for (streamsize index = 0; index < count; ++index) append(text[index]);
        return count;
    }

    int_type overflow(int_type value) override {
        if (traits_type::eq_int_type(value, traits_type::eof())) return traits_type::not_eof(value);
        lock_guard lock(mutex);
        append(traits_type::to_char_type(value));
        return value;
    }

private:
    void append(char value) {
        if (value == '\n') {
            if (lines.size() == 128) lines.pop_front();
            lines.push_back(move(pending));
            pending.clear();
        } else if (pending.size() < 512) {
            pending.push_back(value);
        }
    }

    std::mutex mutex;
    std::deque<string> lines;
    string pending;
};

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
    State(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts) : context(context), input(context), output(context), timer(context), sessions(move(sessions)), history(move(history)), repeater(move(drafts)) {}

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
        repeater.close();
        sessions = {};
        history = {};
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

    void navigate(int offset) {
        if (editing_filter || repeater.input_active()) return;
        if (repeater.visible) repeater.move_selection(offset);
        else model.move_selection(offset);
    }

    void key(unsigned char value) {
        if (!escape.empty()) {
            escape.push_back(static_cast<char>(value));
            if (escape.size() == 2 && (value == '[' || value == 'O')) return;
            if (escape.size() >= 3 && value >= 0x40 && value <= 0x7e) {
                if (escape == "\x1b[200~") pasting = true;
                else if (escape == "\x1b[201~") pasting = false;
                else if (!pasting) {
                    if (escape == "\x1b[A" || escape == "\x1bOA") navigate(-1);
                    if (escape == "\x1b[B" || escape == "\x1bOB") navigate(1);
                }
                escape.clear();
            } else if (escape.size() == 2 || escape.size() > 16) {
                if (!pasting) {
                    editing_filter = false;
                    repeater.cancel_input();
                }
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
            if (editing_filter && value >= 32 && value <= 126 && filter_text.size() < 32) filter_text.push_back(static_cast<char>(value));
            else repeater.paste_character(value);
            return;
        }
        if (repeater.input_active()) {
            repeater.key(value);
            return;
        }
        if (editing_filter) {
            if (value == '\r' || value == '\n') {
                model.set_packet_filter(filter_text);
                editing_filter = false;
            } else if (value == 127 || value == 8) {
                if (!filter_text.empty()) filter_text.pop_back();
            } else if (value >= 32 && value <= 126 && filter_text.size() < 32) {
                filter_text.push_back(static_cast<char>(value));
            }
            return;
        }
        if (value == 'q' || value == 4) context.stop();
        else if (value == '\t') {
            model.next_session();
            repeater.refresh(model.session);
        }
        else if (value == 'j') navigate(1);
        else if (value == 'k') navigate(-1);
        else if (value == '[' || value == ']') {
            if (repeater.visible) repeater.scroll(value == '[' ? -5 : 5);
            else model.scroll_detail(value == '[' ? -5 : 5);
        }
        else if (value == 'v') {
            repeater.visible = !repeater.visible;
            if (repeater.visible) model.paused = true;
        }
        else if (value == 'n' && !repeater.visible) {
            repeater.refresh(model.session);
            if (model.session && !model.history.entries.empty()) {
                repeater.create(model.history.entries[model.selected]);
                model.paused = true;
            } else repeater.message = "Select a retained packet first.";
            model.message = repeater.message;
        }
        else if (repeater.visible) repeater.key(value);
        else if (value == ' ') model.toggle_pause();
        else if (value == 'd') model.cycle_direction();
        else if (value == 'f') {
            editing_filter = true;
            filter_text.clear();
            if (!model.paused) model.toggle_pause();
        }
    }

    void tick() {
        if (stopped) return;
        model.refresh(sessions(), history);
        repeater.refresh(model.session);
        if (!writing) {
            winsize size{};
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
                context.stop();
                return;
            }
            auto lines = model.render(size.ws_col, size.ws_row, logs.recent());
            if (repeater.visible) lines = repeater.render(move(lines), size.ws_col);
            if (editing_filter && lines.size() >= 2) lines[lines.size() - 2] = "Packet ID (decimal/0x..., blank=all, Esc cancels): " + filter_text;
            auto frame = make_shared<string>(entered ? "\x1b[H" : "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[H\x1b[2J");
            entered = true;
            const size_t width = size.ws_col > 0 ? size.ws_col - 1 : 0;
            for (size_t index = 0; index < lines.size() && index < size.ws_row; ++index) {
                if (index != 0) *frame += "\r\n";
                *frame += terminal_text(lines[index], width) + "\x1b[K";
            }
            *frame += "\x1b[J";
            writing = true;
            async_write(output, buffer(*frame), [self = shared_from_this(), frame](const error_code& error, size_t) {
                self->writing = false;
                if (error && !self->stopped) self->context.stop();
            });
        }
        if (!escape.empty() && std::chrono::steady_clock::now() >= escape_deadline) {
            if (escape == "\x1b") {
                editing_filter = false;
                repeater.cancel_input();
                model.message.clear();
            }
            escape.clear();
        }
        timer.expires_after(milliseconds(250));
        timer.async_wait([self = shared_from_this()](const error_code& error) {
            if (!error && !self->stopped) self->tick();
        });
    }

    io_context& context;
    stream_descriptor input;
    stream_descriptor output;
    steady_timer timer;
    SessionReader sessions;
    HistorySnapshotReader history;
    TuiModel model;
    TuiRepeater repeater;
    bool pasting = false;
    TerminalLog logs;
    streambuf* previous_output = nullptr;
    streambuf* previous_error = nullptr;
    termios original{};
    int input_flags = -1;
    int output_flags = -1;
    array<char, 256> keys{};
    string escape;
    std::chrono::steady_clock::time_point escape_deadline{};
    string filter_text;
    bool configured = false;
    bool entered = false;
    bool stopped = false;
    bool writing = false;
    bool editing_filter = false;
};

bool TerminalUi::supported() {
    const char* terminal = std::getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && string_view(terminal) != "dumb";
}

TerminalUi::TerminalUi(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts) : state(make_shared<State>(context, move(sessions), move(history), move(drafts))) {
    state->initialize();
}

TerminalUi::~TerminalUi() {
    stop();
}

void TerminalUi::start() {
    state->read();
    state->tick();
}

void TerminalUi::stop() {
    state->stop();
}

}
