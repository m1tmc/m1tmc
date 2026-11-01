// SPDX-License-Identifier: MPL-2.0

#pragma once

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
void create_private_directory(const std::filesystem::path& directory);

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
