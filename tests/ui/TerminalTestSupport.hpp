// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif
namespace m1tmc::test {

class TerminalRestoreCheck {
public:
    TerminalRestoreCheck() {
#ifdef _WIN32
        require(GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &input), "Terminal fixture must read the input mode.");
        require(GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &output), "Terminal fixture must read the output mode.");

        input_encoding = GetConsoleCP();
        output_encoding = GetConsoleOutputCP();
#else
        input = fcntl(STDIN_FILENO, F_GETFL);
        output = fcntl(STDOUT_FILENO, F_GETFL);

        require(tcgetattr(STDIN_FILENO, &original) == 0, "Terminal fixture must read the original settings.");
#endif
    }

    void verify() const {
#ifdef _WIN32
        DWORD current_input = 0;
        DWORD current_output = 0;

        require(
            GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &current_input) &&
            GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &current_output) &&
            current_input == input &&
            current_output == output &&
            GetConsoleCP() == input_encoding &&
            GetConsoleOutputCP() == output_encoding,
            "Terminal exit must restore console modes and encodings."
        );
#else
        termios restored{};

        require(
            tcgetattr(STDIN_FILENO, &restored) == 0 &&
            restored.c_lflag == original.c_lflag &&
            restored.c_iflag == original.c_iflag,
            "Terminal exit must restore terminal settings."
        );
        require(fcntl(STDIN_FILENO, F_GETFL) == input && fcntl(STDOUT_FILENO, F_GETFL) == output, "Terminal exit must restore descriptor flags.");
#endif
    }

private:
#ifdef _WIN32
    DWORD input = 0;
    DWORD output = 0;
    UINT input_encoding = 0;
    UINT output_encoding = 0;
#else
    int input = -1;
    int output = -1;
    termios original{};
#endif
};

}
