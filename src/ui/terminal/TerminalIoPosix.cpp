// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalIo.hpp"

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <system_error>
#include <termios.h>
#include <unistd.h>
#include <utility>

namespace m1tmc {

struct TerminalIo::State {
    explicit State(boost::asio::io_context& context) : input(context), output(context) {}

    boost::asio::posix::stream_descriptor input;
    boost::asio::posix::stream_descriptor output;

    termios original{};
    int input_flags = -1;
    int output_flags = -1;
    bool configured = false;
    bool stopped = false;
};

namespace {

void assign_duplicate(boost::asio::posix::stream_descriptor& stream, int source) {
    const int descriptor = dup(source);

    if (descriptor < 0) {
        throw std::system_error(errno, std::generic_category(), "Could not duplicate terminal descriptor");
    }

    boost::system::error_code error;
    stream.assign(descriptor, error);

    if (error) {
        ::close(descriptor);
        throw boost::system::system_error(error);
    }
}

}

TerminalIo::TerminalIo(boost::asio::io_context& context) : state(std::make_unique<State>(context)) {}

TerminalIo::~TerminalIo() {
    stop();
}

bool TerminalIo::supported() {
    const char* terminal = std::getenv("TERM");

    return
        isatty(STDIN_FILENO) &&
        isatty(STDOUT_FILENO) &&
        terminal &&
        *terminal &&
        std::string_view(terminal) != "dumb";
}

void TerminalIo::initialize() {
    if (!supported()) {
        throw std::runtime_error("The TUI needs interactive stdin and stdout. Set TERM to a value other than dumb");
    }

    if (tcgetattr(STDIN_FILENO, &state->original) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not read terminal settings");
    }

    state->input_flags = fcntl(STDIN_FILENO, F_GETFL);
    state->output_flags = fcntl(STDOUT_FILENO, F_GETFL);

    if (state->input_flags < 0 || state->output_flags < 0) {
        throw std::system_error(errno, std::generic_category(), "Could not read terminal flags");
    }

    assign_duplicate(state->input, STDIN_FILENO);
    assign_duplicate(state->output, STDOUT_FILENO);

    auto settings = state->original;
    settings.c_lflag &= ~(ICANON | ECHO | IEXTEN | ISIG);
    settings.c_iflag &= ~(IXON | ICRNL | INLCR | IGNCR | ISTRIP);
    settings.c_cc[VMIN] = 1;
    settings.c_cc[VTIME] = 0;
    settings.c_cc[VSUSP] = _POSIX_VDISABLE;

    if (tcsetattr(STDIN_FILENO, TCSANOW, &settings) != 0) {
        throw std::system_error(errno, std::generic_category(), "Could not configure terminal input");
    }

    state->configured = true;
}

void TerminalIo::stop(std::string_view restore) {
    if (state->stopped) {
        return;
    }

    state->stopped = true;

    boost::system::error_code ignored;
    state->input.close(ignored);
    state->output.close(ignored);

    if (state->configured) {
        tcsetattr(STDIN_FILENO, TCSANOW, &state->original);
        fcntl(STDIN_FILENO, F_SETFL, state->input_flags);
        fcntl(STDOUT_FILENO, F_SETFL, state->output_flags);
    }

    if (!restore.empty()) {
        const auto written = ::write(STDOUT_FILENO, restore.data(), restore.size());
        static_cast<void>(written);
    }
}

std::optional<TerminalDimensions> TerminalIo::dimensions() const {
    winsize size{};

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
        return {};
    }

    return TerminalDimensions{size.ws_col, size.ws_row};
}

void TerminalIo::async_read(std::span<char> bytes, ReadHandler handler) {
    state->input.async_read_some(boost::asio::buffer(bytes.data(), bytes.size()), std::move(handler));
}

void TerminalIo::async_write(std::shared_ptr<std::string> frame, WriteHandler handler) {
    boost::asio::async_write(state->output, boost::asio::buffer(*frame), [frame, handler = std::move(handler)](boost::system::error_code error, std::size_t) {
        handler(error);
    });
}

}
