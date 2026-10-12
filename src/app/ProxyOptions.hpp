#pragma once

#include "capture/PlayPacketCaptureOptions.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"
#include "transport/PlayLogMode.hpp"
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
    std::string target_host;
    std::uint16_t target_port = 0;
    PlayLogMode play_log = PlayLogMode::All;
    PlayPacketTransformConfig transforms;
    std::optional<std::filesystem::path> agent_socket;
    std::optional<std::filesystem::path> capture_path;
    PlayPacketCaptureOptions capture;
    bool tui = false;
};

std::expected<ProxyOptions, std::string> parse_proxy_options(std::span<const std::string_view> arguments);
std::string_view proxy_usage();

}
