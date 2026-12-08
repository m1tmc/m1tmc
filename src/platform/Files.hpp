// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace m1tmc {

std::filesystem::path configuration_directory();
std::filesystem::path data_directory();
std::filesystem::path default_agent_socket();

std::expected<void, std::string> atomic_save(const std::filesystem::path& file, std::string_view data);
std::expected<std::string, std::string> read_bounded_file(const std::filesystem::path& file, std::size_t maximum_bytes, std::string_view regular_file_error = "Choose an available regular file.");
std::expected<void, std::string> save_new_file(const std::filesystem::path& file, std::string_view data, std::string_view open_error = "Could not create the file. Choose a writable path that does not already exist.");

void create_private_directory(const std::filesystem::path& directory);

class AgentSocketFile {
public:
    explicit AgentSocketFile(std::filesystem::path file);
    ~AgentSocketFile();

    std::filesystem::path prepare(std::size_t maximum_path_bytes);
    void claim();
    void publish();
    void remove();

private:
    struct State;
    std::unique_ptr<State> state;
};

}
