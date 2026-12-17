// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <nlohmann/json.hpp>

#include <expected>
#include <filesystem>
#include <stop_token>

namespace m1tmc {

std::expected<nlohmann::json, std::string> capture_profile(const std::filesystem::path& path, std::stop_token stop = {});

}
