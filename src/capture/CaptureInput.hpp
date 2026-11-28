// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <filesystem>
#include <fstream>
#include <memory>

namespace m1tmc {

#ifdef _WIN32
class CaptureInput : public std::istream {
public:
    CaptureInput();
    explicit CaptureInput(const std::filesystem::path& file, std::ios::openmode mode = std::ios::binary);
    CaptureInput(CaptureInput&& other) noexcept;
    CaptureInput& operator=(CaptureInput&& other) noexcept;
    ~CaptureInput();

    void open(const std::filesystem::path& file, std::ios::openmode mode = std::ios::binary);
    void close();

private:
    struct State;

    std::unique_ptr<State> state;
};
#else
using CaptureInput = std::ifstream;
#endif

}
