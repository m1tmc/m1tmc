// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "app/PacketLogging.hpp"
#include "capture/PlayPacketCaptureOptions.hpp"
#include "transport/ProxyMode.hpp"

#include <boost/asio/ip/tcp.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

struct ProxyOptions {
    ProxyMode mode = ProxyMode::Relay;
    boost::asio::ip::tcp::endpoint listen;
    bool automatic_listen_port = false;
    std::string target_host;
    std::uint16_t target_port = 0;
    PlayLogMode play_log = PlayLogMode::Important;
    std::optional<std::filesystem::path> agent_socket;
    std::optional<std::filesystem::path> capture_path;
    std::optional<std::filesystem::path> script_path;
    std::optional<std::filesystem::path> program_path;
    std::optional<std::filesystem::path> access_path;
    std::optional<std::filesystem::path> inputs_path;
    std::uint64_t program_session = 0;
    PlayPacketCaptureOptions capture;
    bool tui = false;
};

std::expected<ProxyOptions, std::string> parse_proxy_options(std::span<const std::string_view> arguments, std::string_view default_target_port = {});
std::string proxy_usage();

}
