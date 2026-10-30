// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "app/ProxyOptions.hpp"
#include "control/ProxyConnection.hpp"

#include <filesystem>

namespace m1tmc {

ProxySettings default_proxy_settings();
std::filesystem::path default_proxy_settings_path();
std::expected<ProxyOptions, std::string> parse_proxy_settings(const ProxySettings& settings);
std::expected<ProxySettings, std::string> load_proxy_settings(const std::filesystem::path& file);
std::expected<void, std::string> save_proxy_settings(const std::filesystem::path& file, const ProxySettings& settings);

}
