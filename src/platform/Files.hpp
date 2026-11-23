// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

namespace m1tmc {

std::filesystem::path configuration_directory();
std::filesystem::path data_directory();
std::filesystem::path default_agent_socket();
std::expected<void, std::string> atomic_save(const std::filesystem::path& file, std::string_view data);
void create_private_directory(const std::filesystem::path& directory);

inline std::expected<std::string, std::string> read_bounded_file(const std::filesystem::path& file, std::size_t maximum_bytes,
    std::string_view regular_file_error = "Choose an available regular file.") {
    if (file.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
        return std::unexpected("File path contains a null character.");
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) {
        return std::unexpected(std::string(regular_file_error));
    }
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        return std::unexpected("Could not open the file.");
    }
    std::string text;
    std::array<char, 8192> buffer;
    while (input) {
        input.read(buffer.data(), buffer.size());
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > maximum_bytes - text.size()) {
            return std::unexpected("File exceeds its size limit.");
        }
        text.append(buffer.data(), count);
    }
    if (!input.eof() || input.bad()) {
        return std::unexpected("Could not read the complete file.");
    }
    return text;
}

inline std::expected<void, std::string> save_new_file(const std::filesystem::path& file, std::string_view data,
    std::string_view open_error = "Could not create the file. Choose a writable path that does not already exist.") {
    if (file.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
        return std::unexpected("File path contains a null character.");
    }
    std::ofstream output(file, std::ios::binary | std::ios::out | std::ios::noreplace);
    if (!output) {
        return std::unexpected(std::string(open_error));
    }
    output.write(data.data(), static_cast<std::streamsize>(data.size()));
    output.close();
    if (!output) {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        return std::unexpected("Could not finish writing the file.");
    }
    return {};
}

class AgentSocketFile {
public:
    explicit AgentSocketFile(std::filesystem::path file);
    ~AgentSocketFile();
    void prepare();
    void claim();
    void remove();

private:
    struct State;
    std::unique_ptr<State> state;
};

}
