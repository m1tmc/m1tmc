// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureInput.hpp"

#include <windows.h>

#include <array>
#include <utility>

namespace m1tmc {

struct CaptureInput::State : std::streambuf {
    ~State() {
        close();
    }

    bool open(const std::filesystem::path& file) {
        position = 0;
        handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);

        return handle != INVALID_HANDLE_VALUE;
    }

    void close() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
        }

        setg(nullptr, nullptr, nullptr);
    }

    int_type underflow() override {
        if (gptr() && gptr() < egptr()) {
            return traits_type::to_int_type(*gptr());
        }

        if (handle == INVALID_HANDLE_VALUE) {
            return traits_type::eof();
        }

        DWORD count = 0;

        if (!ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)) {
            throw std::ios_base::failure("Could not read the capture file");
        }

        if (!count) {
            return traits_type::eof();
        }

        position += count;
        setg(bytes.data(), bytes.data(), bytes.data() + count);

        return traits_type::to_int_type(*gptr());
    }

    pos_type seekoff(off_type offset, std::ios::seekdir direction, std::ios::openmode mode) override {
        if (!(mode & std::ios::in) || handle == INVALID_HANDLE_VALUE) {
            return pos_type(off_type(-1));
        }

        DWORD origin = FILE_BEGIN;

        if (direction == std::ios::cur) {
            if (!offset) {
                return pos_type(position - (gptr() ? egptr() - gptr() : 0));
            }

            origin = FILE_CURRENT;

            if (gptr()) {
                offset -= egptr() - gptr();
            }
        } else if (direction == std::ios::end) {
            origin = FILE_END;
        }

        LARGE_INTEGER distance{};
        distance.QuadPart = offset;
        LARGE_INTEGER destination{};

        if (!SetFilePointerEx(handle, distance, &destination, origin)) {
            return pos_type(off_type(-1));
        }

        setg(nullptr, nullptr, nullptr);
        position = destination.QuadPart;

        return pos_type(position);
    }

    pos_type seekpos(pos_type position, std::ios::openmode mode) override {
        return seekoff(static_cast<off_type>(position), std::ios::beg, mode);
    }

    HANDLE handle = INVALID_HANDLE_VALUE;
    LONGLONG position = 0;
    std::array<char, 64 * 1024> bytes{};
};

CaptureInput::CaptureInput() : std::istream(nullptr), state(std::make_unique<State>()) {
    rdbuf(state.get());
}

CaptureInput::CaptureInput(const std::filesystem::path& file, std::ios::openmode mode) : CaptureInput() {
    open(file, mode);
}

CaptureInput::CaptureInput(CaptureInput&& other) noexcept : std::istream(std::move(other)), state(std::move(other.state)) {
    const auto status = rdstate();
    rdbuf(state.get());
    clear(status);
    other.rdbuf(nullptr);
}

CaptureInput& CaptureInput::operator=(CaptureInput&& other) noexcept {
    if (this != &other) {
        std::istream::operator=(std::move(other));
        state = std::move(other.state);

        const auto status = rdstate();
        rdbuf(state.get());
        clear(status);
        other.rdbuf(nullptr);
    }

    return *this;
}

CaptureInput::~CaptureInput() = default;

void CaptureInput::open(const std::filesystem::path& file, std::ios::openmode mode) {
    if (!state) {
        state = std::make_unique<State>();
        rdbuf(state.get());
    }

    state->close();
    clear();

    if ((mode & ~(std::ios::binary | std::ios::in)) || !state->open(file)) {
        setstate(std::ios::failbit);
    }
}

void CaptureInput::close() {
    if (state) {
        state->close();
    }
}

}
