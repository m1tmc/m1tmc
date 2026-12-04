# SPDX-License-Identifier: MPL-2.0

if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 13.3)
    message(FATAL_ERROR "m1tmc requires macOS 13.3 or newer for floating-point std::from_chars/std::to_chars.")
endif()

include(CheckCXXSourceCompiles)
check_cxx_source_compiles([=[
#include <charconv>
#include <expected>
#include <fstream>
#include <stop_token>
#include <thread>
int main() {
    std::expected<double, int> value(1.0);
    char text[64];
    const auto encoded = std::to_chars(text, text + sizeof(text), *value);
    std::from_chars(text, encoded.ptr, *value);
    const auto mode = std::ios::noreplace;
    std::jthread worker([](std::stop_token stop) { (void)stop; });
    return mode == std::ios::openmode{};
}
]=] M1TMC_MACOS_CXX_SUPPORTED)

if(NOT M1TMC_MACOS_CXX_SUPPORTED)
    message(FATAL_ERROR "The macOS C++ library must support expected, jthread/stop_token, ios::noreplace and floating-point charconv. Use Xcode 26 or newer and a deployment target of at least macOS 13.3; see CMake's compile-check log.")
endif()
