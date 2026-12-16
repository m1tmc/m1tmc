// SPDX-License-Identifier: MPL-2.0

#include "ui/terminal/TerminalIo.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::lock_guard;
using std::unique_lock;

namespace {

void check_console(bool success) {
    if (!success) {
        throw std::system_error(GetLastError(), std::system_category(), "TUI requires a Windows console with virtual terminal support");
    }
}

void finish_thread(std::thread& thread) {
    if (!thread.joinable()) {
        return;
    }

    while (WaitForSingleObject(thread.native_handle(), 0) == WAIT_TIMEOUT) {
        CancelSynchronousIo(thread.native_handle());
        WaitForSingleObject(thread.native_handle(), 10);
    }

    thread.join();
}

}

struct TerminalIo::State {
    explicit State(boost::asio::io_context& context) : context(context) {}

    void read_loop() {
        while (true) {
            unique_lock lock(mutex);
            changed.wait(lock, [this] { return stopped || static_cast<bool>(read_handler); });

            if (stopped) {
                return;
            }

            auto handler = std::move(read_handler);
            const auto bytes = read_bytes;
            lock.unlock();

            DWORD count = 0;
            const bool success = ReadFile(input, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr);
            error_code error;

            if (!success) {
                error = {static_cast<int>(GetLastError()), boost::system::system_category()};
            } else if (count == 0) {
                error = boost::asio::error::eof;
            }

            boost::asio::post(context, [handler = std::move(handler), error, count] { handler(error, count); });
        }
    }

    void write_loop() {
        while (true) {
            unique_lock lock(mutex);
            changed.wait(lock, [this] { return stopped || static_cast<bool>(write_handler); });

            if (stopped) {
                return;
            }

            auto handler = std::move(write_handler);
            auto frame = std::move(write_frame);
            lock.unlock();

            std::size_t offset = 0;
            error_code error;

            while (offset < frame->size()) {
                DWORD written = 0;
                const auto count = static_cast<DWORD>(std::min<std::size_t>(frame->size() - offset, 1024 * 1024));

                if (!WriteFile(output, frame->data() + offset, count, &written, nullptr)) {
                    error = {static_cast<int>(GetLastError()), boost::system::system_category()};
                    break;
                }

                if (written == 0) {
                    error = boost::asio::error::eof;
                    break;
                }

                offset += written;
            }

            boost::asio::post(context, [handler = std::move(handler), error] { handler(error); });
        }
    }

    boost::asio::io_context& context;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);

    DWORD input_mode = 0;
    DWORD output_mode = 0;
    UINT input_encoding = 0;
    UINT output_encoding = 0;
    CONSOLE_CURSOR_INFO cursor{};
    bool cursor_saved = false;
    bool configured = false;
    bool stopped = false;

    std::mutex mutex;
    std::condition_variable changed;
    std::thread reader;
    std::thread writer;

    std::span<char> read_bytes;
    ReadHandler read_handler;

    std::shared_ptr<std::string> write_frame;
    WriteHandler write_handler;
};

TerminalIo::TerminalIo(boost::asio::io_context& context) : state(std::make_unique<State>(context)) {}

TerminalIo::~TerminalIo() {
    stop();
}

bool TerminalIo::supported() {
    DWORD mode = 0;

    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) && GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode);
}

void TerminalIo::initialize() {
    check_console(GetConsoleMode(state->input, &state->input_mode));
    check_console(GetConsoleMode(state->output, &state->output_mode));

    state->input_encoding = GetConsoleCP();
    state->output_encoding = GetConsoleOutputCP();
    state->cursor_saved = GetConsoleCursorInfo(state->output, &state->cursor);
    state->configured = true;

    const DWORD enabled_input = state->input_mode | ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_EXTENDED_FLAGS;
    const DWORD disabled_input = ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE;
    const DWORD input_mode = enabled_input & ~disabled_input;

    check_console(SetConsoleMode(state->input, input_mode));
    check_console(SetConsoleMode(state->output, state->output_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT));
    check_console(SetConsoleCP(CP_UTF8));
    check_console(SetConsoleOutputCP(CP_UTF8));

    state->reader = std::thread([this] { state->read_loop(); });
    state->writer = std::thread([this] { state->write_loop(); });
}

void TerminalIo::stop(std::string_view restore) {
    {
        lock_guard lock(state->mutex);

        if (state->stopped) {
            return;
        }

        state->stopped = true;
        state->read_handler = {};
        state->write_handler = {};
        state->write_frame.reset();
    }

    state->changed.notify_all();
    finish_thread(state->reader);
    finish_thread(state->writer);

    if (!restore.empty() && state->configured) {
        DWORD written = 0;
        WriteFile(state->output, restore.data(), static_cast<DWORD>(restore.size()), &written, nullptr);
    }

    if (state->configured) {
        if (state->cursor_saved) {
            SetConsoleCursorInfo(state->output, &state->cursor);
        }
        SetConsoleMode(state->input, state->input_mode);
        SetConsoleMode(state->output, state->output_mode);
        SetConsoleCP(state->input_encoding);
        SetConsoleOutputCP(state->output_encoding);
    }
}

std::optional<TerminalDimensions> TerminalIo::dimensions() const {
    CONSOLE_SCREEN_BUFFER_INFO information{};

    if (!GetConsoleScreenBufferInfo(state->output, &information)) {
        return {};
    }

    return TerminalDimensions{
        static_cast<std::size_t>(information.srWindow.Right - information.srWindow.Left + 1),
        static_cast<std::size_t>(information.srWindow.Bottom - information.srWindow.Top + 1)
    };
}

void TerminalIo::async_read(std::span<char> bytes, ReadHandler handler) {
    lock_guard lock(state->mutex);

    if (state->stopped || state->read_handler) {
        throw std::logic_error("Terminal input is stopped or already pending");
    }

    state->read_bytes = bytes;
    state->read_handler = std::move(handler);
    state->changed.notify_all();
}

void TerminalIo::async_write(std::shared_ptr<std::string> frame, WriteHandler handler) {
    lock_guard lock(state->mutex);

    if (state->stopped || state->write_handler) {
        throw std::logic_error("Terminal output is stopped or already pending");
    }

    state->write_frame = std::move(frame);
    state->write_handler = std::move(handler);
    state->changed.notify_all();
}

}
