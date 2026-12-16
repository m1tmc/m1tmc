// SPDX-License-Identifier: MPL-2.0

#include "ui/TerminalTestSupport.hpp"
#include "ui/terminal/TerminalIo.hpp"
#include "ui/terminal/TerminalUi.hpp"

#include <boost/asio/steady_timer.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using m1tmc::test::require;

class ConsoleFixture {
public:
    ConsoleFixture() {
        input = open(L"CONIN$");

        if (input == INVALID_HANDLE_VALUE) {
            require(AllocConsole(), "Native terminal tests must allocate a Windows console.");

            allocated = true;
            input = open(L"CONIN$");
        }
        output = open(L"CONOUT$");

        require(input != INVALID_HANDLE_VALUE && output != INVALID_HANDLE_VALUE, "Native console handles must open.");

        SetStdHandle(STD_INPUT_HANDLE, input);
        SetStdHandle(STD_OUTPUT_HANDLE, output);
    }

    ~ConsoleFixture() {
        SetStdHandle(STD_INPUT_HANDLE, previous_input);
        SetStdHandle(STD_OUTPUT_HANDLE, previous_output);
        CloseHandle(input);
        CloseHandle(output);

        if (allocated) {
            FreeConsole();
        }
    }

    HANDLE input = INVALID_HANDLE_VALUE;
    HANDLE output = INVALID_HANDLE_VALUE;

private:
    static HANDLE open(const wchar_t* file) {
        return CreateFileW(file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }

    HANDLE previous_input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE previous_output = GetStdHandle(STD_OUTPUT_HANDLE);
    bool allocated = false;
};

int check_terminal() {
    require(_putenv_s("NO_COLOR", "") == 0, "Enable terminal color detection for the restoration check.");

    ConsoleFixture console;
    const m1tmc::test::TerminalRestoreCheck restoration;
    boost::asio::io_context context;
    m1tmc::TerminalIo terminal(context);
    CONSOLE_CURSOR_INFO cursor{};
    require(GetConsoleCursorInfo(console.output, &cursor), "Read the initial cursor state.");

    require(m1tmc::TerminalIo::supported(), "Native Windows consoles must be supported without TERM.");

    terminal.initialize();

    DWORD mode = 0;
    GetConsoleMode(console.input, &mode);

    require((mode & ENABLE_VIRTUAL_TERMINAL_INPUT) && !(mode & (ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)), "Console input must deliver virtual terminal sequences and control bytes without line buffering.");

    GetConsoleMode(console.output, &mode);

    require(
        (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) &&
        GetConsoleCP() == CP_UTF8 &&
        GetConsoleOutputCP() == CP_UTF8,
        "Console output and input must support UTF-8 and virtual terminal rendering."
    );

    const auto size = terminal.dimensions();

    require(
        size &&
        size->columns > 0 &&
        size->rows > 0,
        "Native console dimensions must be available."
    );

    std::array<char, 32> input{};

    bool read = false;
    bool written = false;
    terminal.async_read(input, [&](auto error, std::size_t count) {
        require(
            !error &&
            count == 1 &&
            input[0] == 'x',
            "Native console input must reach the existing byte parser."
        );
        read = true;
    });
    terminal.async_write(std::make_shared<std::string>("\x1b[Hnative terminal 商"), [&](auto error) {
        require(!error, "Native console output must complete asynchronously.");
        written = true;
    });
    boost::asio::steady_timer inject(context, std::chrono::milliseconds(20));
    inject.async_wait([&](auto error) {
        require(!error && !read, "Pending console input must not block the proxy's event loop.");
        INPUT_RECORD key{};
        key.EventType = KEY_EVENT;
        key.Event.KeyEvent.bKeyDown = TRUE;
        key.Event.KeyEvent.wRepeatCount = 1;
        key.Event.KeyEvent.uChar.UnicodeChar = L'x';
        DWORD count = 0;
        require(WriteConsoleInputW(console.input, &key, 1, &count) && count == 1, "The console input fixture must deliver a key.");
    });
    boost::asio::steady_timer deadline(context, std::chrono::seconds(3));
    deadline.async_wait([&](auto) { context.stop(); });

    while (!read || !written) {
        require(context.run_one() != 0, "Console input and output must finish before the test deadline.");
    }

    terminal.async_read(input, [](auto, auto) {});

    auto changed_cursor = cursor;
    changed_cursor.bVisible = !cursor.bVisible;
    require(SetConsoleCursorInfo(console.output, &changed_cursor), "Change the cursor before stopping the terminal.");

    const auto stopping = std::chrono::steady_clock::now();
    terminal.stop("\x1b[0m");

    require(std::chrono::steady_clock::now() - stopping < std::chrono::seconds(3), "Shutdown must cancel pending native console reads.");

    restoration.verify();
    require(
        GetConsoleCursorInfo(console.output, &changed_cursor) &&
        changed_cursor.bVisible == cursor.bVisible &&
        changed_cursor.dwSize == cursor.dwSize,
        "Stopping must restore cursor visibility and size."
    );

    m1tmc::ProxyConnectionAccess connection;
    connection.snapshot = [] { return m1tmc::ProxyConnectionSnapshot{}; };
    connection.start = [](const m1tmc::ProxySettings&) { return std::expected<void, std::string>{}; };

    {
        m1tmc::TerminalUi home(context, {}, {}, {}, {}, {}, {}, connection);
    }

    restoration.verify();

    connection.snapshot = []() -> m1tmc::ProxyConnectionSnapshot { throw std::runtime_error("initial snapshot unavailable"); };
    bool failed = false;
    try {
        m1tmc::TerminalUi home(context, {}, {}, {}, {}, {}, {}, std::move(connection));
    } catch (const std::runtime_error& error) {
        failed = std::string(error.what()) == "initial snapshot unavailable";
    }

    require(failed, "Exercise cleanup after terminal initialization but before the connection UI is ready.");
    restoration.verify();
    return 0;
}

}

int main() {
    return m1tmc::test::run(check_terminal);
}
