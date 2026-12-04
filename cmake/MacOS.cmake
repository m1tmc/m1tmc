# SPDX-License-Identifier: MPL-2.0

if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 13.3)
    message(FATAL_ERROR "m1tmc requires macOS 13.3 or newer for floating-point std::to_chars.")
endif()

set(M1TMC_MACOS_CXX_FAILURES "")
set(M1TMC_MACOS_CXX_LOG "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/M1tmcMacOSCxxChecks.log")
file(WRITE "${M1TMC_MACOS_CXX_LOG}"
    "Compiler: ${CMAKE_CXX_COMPILER}\n"
    "Compiler version: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\n"
    "SDK: ${CMAKE_OSX_SYSROOT}\n"
    "Architecture: ${CMAKE_OSX_ARCHITECTURES}\n"
    "Deployment target: ${CMAKE_OSX_DEPLOYMENT_TARGET}\n"
)

function(m1tmc_check_macos_cxx feature source)
    set(source_file "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/m1tmc-macos-${feature}.cpp")
    file(WRITE "${source_file}" "${source}")

    try_compile(M1TMC_MACOS_${feature}_SUPPORTED
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/m1tmc-macos-${feature}"
        SOURCES "${source_file}" ${ARGN}
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES:STRING=${CMAKE_CURRENT_SOURCE_DIR}/src;${fast_float_SOURCE_DIR}/include"
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        OUTPUT_VARIABLE output
    )

    file(APPEND "${M1TMC_MACOS_CXX_LOG}" "\n${feature}: ${M1TMC_MACOS_${feature}_SUPPORTED}\n${source}\n${output}\n")

    if(M1TMC_MACOS_${feature}_SUPPORTED)
        message(STATUS "macOS C++ ${feature}: supported")
    else()
        message(STATUS "macOS C++ ${feature}: failed\n${output}")
        list(APPEND M1TMC_MACOS_CXX_FAILURES "${feature}")
        set(M1TMC_MACOS_CXX_FAILURES "${M1TMC_MACOS_CXX_FAILURES}" PARENT_SCOPE)
    endif()
endfunction()

m1tmc_check_macos_cxx(EXPECTED [=[
#include <expected>

int main() {
    std::expected<double, int> value(1.0);

    return value.value() == 1.0 ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(STOP_TOKEN [=[
#include <stop_token>

int main() {
    std::stop_source source;
    const auto token = source.get_token();

    source.request_stop();

    return token.stop_requested() ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(JTHREAD [=[
#include <stop_token>
#include <thread>

int main() {
    std::jthread worker([](std::stop_token stop) { (void)stop; });

    worker.request_stop();
    worker.join();

    return 0;
}
]=])

m1tmc_check_macos_cxx(IOS_NOREPLACE [=[
#include <fstream>

int main() {
    std::ofstream file("m1tmc-compatibility-check", std::ios::out | std::ios::noreplace);

    return file.is_open() ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(FLOAT_CHARCONV [=[
#include "codec/FloatParsing.hpp"

#include <charconv>

int main() {
    double value = 1.0;
    float single = 1.0f;
    char text[64];

    const auto encoded = std::to_chars(text, text + sizeof(text), value);
    const auto decoded = m1tmc::parse_float(text, encoded.ptr, value);

    const auto single_encoded = std::to_chars(text, text + sizeof(text), single);
    const auto single_decoded = m1tmc::parse_float(text, single_encoded.ptr, single);

    return encoded.ec == std::errc{} && decoded.ec == std::errc{} &&
        single_encoded.ec == std::errc{} && single_decoded.ec == std::errc{} ? 0 : 1;
}
]=] "${CMAKE_CURRENT_SOURCE_DIR}/src/codec/FloatParsing.cpp")

m1tmc_check_macos_cxx(SHARED_SNAPSHOT [=[
#include <memory>
#include <mutex>

int main() {
    std::mutex mutex;
    std::shared_ptr<const int> published;

    {
        const std::lock_guard lock(mutex);

        published = std::make_shared<const int>(42);
    }

    const std::lock_guard lock(mutex);
    const auto snapshot = published;

    return *snapshot == 42 ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(SYNCHRONIZED_OUTPUT [=[
#include "platform/SynchronizedOutput.hpp"

#include <sstream>

int main() {
    std::ostringstream destination;

    {
        m1tmc::SynchronizedOutput output(destination);
        output << "complete " << 42 << '\n';
    }

    return destination.str() == "complete 42\n" ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(FORMAT [=[
#include <format>

int main() {
    return std::format("{:x}", 255) == "ff" ? 0 : 1;
}
]=])

m1tmc_check_macos_cxx(BARRIER [=[
#include <barrier>
#include <thread>

int main() {
    std::barrier ready(2);
    std::thread worker([&] { ready.arrive_and_wait(); });

    ready.arrive_and_wait();
    worker.join();

    return 0;
}
]=])

m1tmc_check_macos_cxx(LIBRARY [=[
#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <future>
#include <source_location>
#include <span>
#include <string>
#include <variant>

int main() {
    std::array values{3, 1, 2};
    std::span view(values);

    std::ranges::sort(view);

    const std::string text = "compatibility";
    const std::variant<int, std::string> value(42);
    const auto location = std::source_location::current();
    auto task = std::async(std::launch::async, [] { return std::filesystem::temp_directory_path(); });

    return text.contains("compat") && std::get<int>(value) == 42 &&
        std::popcount(3u) == 2 && location.line() && !task.get().empty() &&
        std::ranges::equal(view, std::array{1, 2, 3}) ? 0 : 1;
}
]=])

if(M1TMC_MACOS_CXX_FAILURES)
    message(FATAL_ERROR "macOS C++ compatibility checks failed: ${M1TMC_MACOS_CXX_FAILURES}. Compiler diagnostics are above and in ${M1TMC_MACOS_CXX_LOG}. Xcode 26 or newer and a deployment target of at least macOS 13.3 are required; inspect the failed checks before changing toolchain or deployment settings.")
endif()
