// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace m1tmc {

struct ProcessTreeResult {
    std::optional<int> exit_code;
    std::string output;
};

ProcessTreeResult run_process_tree(const std::vector<std::filesystem::path>& command, std::chrono::milliseconds timeout, std::stop_token stop, std::size_t output_limit);

}
