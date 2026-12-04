// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"

#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace m1tmc::test {

inline void read_agent_reply(boost::asio::io_context& context, boost::asio::local::stream_protocol::socket& client, std::span<std::byte> response, std::string_view operation, std::source_location location = std::source_location::current()) {
    struct ReplyRead {
        std::vector<std::byte> bytes;
        boost::system::error_code error;
        std::size_t count = 0;
        bool complete = false;
    };

    auto result = std::make_shared<ReplyRead>();
    result->bytes.resize(response.size());

    boost::asio::async_read(client, boost::asio::buffer(result->bytes), [result](const boost::system::error_code& error, std::size_t count) {
        result->error = error;
        result->count = count;
        result->complete = true;
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    context.restart();

    while (!result->complete) {
        if (std::chrono::steady_clock::now() >= deadline || context.run_one_until(deadline) == 0) {
            boost::system::error_code ignored;
            client.cancel(ignored);

            require(false, std::string(operation) + ": timed out waiting for " + std::to_string(response.size()) + " reply bytes.", location);
        }
    }

    require(
        !result->error && result->count == response.size(),
        std::string(operation) + ": read " + std::to_string(result->count) + '/' + std::to_string(response.size()) + " reply bytes, error=" + result->error.category().name() + ':' + std::to_string(result->error.value()) + " (" + result->error.message() + ").",
        location
    );

    std::copy(result->bytes.begin(), result->bytes.end(), response.begin());
}

class AgentSocketDirectory {
public:
    explicit AgentSocketDirectory(std::string_view prefix) : directory(temporary_directory(prefix)) {}

    ~AgentSocketDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    std::filesystem::path socket_path() const {
        return directory / "agent.sock";
    }

private:
    std::filesystem::path directory;
};

inline bool agent_socket_path_exists(const std::filesystem::path& file) {
#ifdef _WIN32
    if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return true;
    }

    const DWORD error = GetLastError();

    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        return false;
    }

    throw std::system_error(error, std::system_category(), "Could not inspect the agent socket path");
#else
    return std::filesystem::exists(file);
#endif
}

inline bool is_agent_socket(const std::filesystem::path& file) {
#ifdef _WIN32
    const HANDLE raw_handle = CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);

    if (raw_handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();

        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return false;
        }

        throw std::system_error(error, std::system_category(), "Could not open the agent socket reparse point");
    }

    const std::unique_ptr<void, decltype(&CloseHandle)> handle(raw_handle, CloseHandle);
    FILE_ATTRIBUTE_TAG_INFO tag{};

    if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &tag, sizeof(tag))) {
        throw std::system_error(GetLastError(), std::system_category(), "Could not inspect the agent socket reparse tag");
    }

    return tag.ReparseTag == IO_REPARSE_TAG_AF_UNIX;
#else
    return std::filesystem::is_socket(file);
#endif
}

}
