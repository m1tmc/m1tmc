// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyOptions.hpp"

#include <boost/asio/ip/address.hpp>

#include <charconv>

namespace m1tmc {

using std::expected;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::u8string;
using std::uint16_t;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr unsigned int MAXIMUM_TCP_PORT = 65535;

optional<uint16_t> parse_port(string_view text) {
    unsigned value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value == 0 || value > MAXIMUM_TCP_PORT) {
        return nullopt;
    }
    return static_cast<uint16_t>(value);
}

expected<ProxyMode, string> parse_proxy_mode(string_view value) {
    if (value == "relay") {
        return ProxyMode::Relay;
    }
    if (value == "offline-intercept") {
        return ProxyMode::OfflineIntercept;
    }
    if (value == "agent-intercept") {
        return ProxyMode::AgentIntercept;
    }
    return unexpected("Mode must be relay, offline-intercept or agent-intercept.");
}

expected<PlayLogMode, string> parse_play_log_mode(string_view value) {
    if (value == "all") {
        return PlayLogMode::All;
    }
    if (value == "important") {
        return PlayLogMode::Important;
    }
    if (value == "none") {
        return PlayLogMode::None;
    }
    return unexpected("Play log mode must be all, important or none.");
}

expected<void, string> apply_proxy_option(ProxyOptions& options, string_view option, string_view value) {
    if (option == "--play-log") {
        const auto mode = parse_play_log_mode(value);
        if (!mode) {
            return unexpected(mode.error());
        }
        options.play_log = *mode;
    } else if (option == "--tui") {
        if (value != "on" && value != "off") {
            return unexpected("TUI must be on or off.");
        }
        options.tui = value == "on";
    } else if (option == "--capture") {
        options.capture_path = path(u8string(value.begin(), value.end()));
    } else if (option == "--script") {
        if (value.empty()) {
            return unexpected("JavaScript requires a nonempty file path.");
        }
        options.script_path = path(u8string(value.begin(), value.end()));
    } else if (option.starts_with("--capture-")) {
        return apply_capture_option(options.capture, option, value);
    } else if (option == "--agent-socket") {
        options.agent_socket = path(u8string(value.begin(), value.end()));
    } else {
        return unexpected("Unknown option: " + string(option));
    }
    return {};
}

expected<void, string> validate_proxy_options(const ProxyOptions& options, bool capture_options_set) {
    if (options.mode == ProxyMode::AgentIntercept && !options.agent_socket) {
        return unexpected("Agent interception requires --agent-socket.");
    }
    if (capture_options_set && !options.capture_path) {
        return unexpected("Capture options require --capture <path>.");
    }
    return {};
}

expected<void, string> set_proxy_endpoints(ProxyOptions& options, span<const string_view> endpoints) {
    const auto listen_port = parse_port(endpoints[1]);
    const auto target_port = parse_port(endpoints[3]);
    if (!listen_port) {
        return unexpected("Minecraft port (local listen port) must be an integer between 1 and 65535.");
    }
    if (!target_port) {
        return unexpected("Server port must be an integer between 1 and 65535.");
    }
    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(endpoints[0], error);
    if (error) {
        return unexpected("Minecraft address (local listen address) must be an IP address, such as 127.0.0.1.");
    }
    const auto host = endpoints[2];
    if (host.empty() || host.find_first_of(" /\\\t\r\n[]") != string_view::npos) {
        return unexpected("Enter only the Minecraft server hostname or IP address, without a URL, path, spaces or brackets. Set its port separately.");
    }
    if (host.find(':') != string_view::npos) {
        const auto target_address = boost::asio::ip::make_address(host, error);
        if (error || !target_address.is_v6()) {
            return unexpected("Enter the server address and Server port separately. For IPv6, enter the address without brackets.");
        }
    }
    options.listen = {address, *listen_port};
    options.target_host = endpoints[2];
    options.target_port = *target_port;
    return {};
}

}

expected<ProxyOptions, string> parse_proxy_options(span<const string_view> arguments) {
    if (arguments.size() < 6 || arguments[0] != "--mode") {
        return unexpected(string(proxy_usage()));
    }
    const auto mode = parse_proxy_mode(arguments[1]);
    if (!mode) {
        return unexpected(mode.error());
    }
    ProxyOptions options;
    options.mode = *mode;
    const size_t endpoint_offset = arguments.size() - 4;
    bool capture_options_set = false;
    for (size_t index = 2; index < endpoint_offset; index += 2) {
        if (index + 1 == endpoint_offset) {
            return unexpected("Proxy option is missing its value.");
        }
        const auto applied = apply_proxy_option(options, arguments[index], arguments[index + 1]);
        if (!applied) {
            return unexpected(applied.error());
        }
        if (arguments[index].starts_with("--capture-")) {
            capture_options_set = true;
        }
    }
    const auto valid = validate_proxy_options(options, capture_options_set);
    if (!valid) {
        return unexpected(valid.error());
    }
    if (options.tui) {
        options.play_log = PlayLogMode::None;
    }
    const auto endpoints = set_proxy_endpoints(options, arguments.subspan(endpoint_offset));
    if (!endpoints) {
        return unexpected(endpoints.error());
    }
    return options;
}

string_view proxy_usage() {
    return "Usage: m1tmc (opens Home and Settings in an interactive terminal)\n"
           "       m1tmc --mode <relay|offline-intercept|agent-intercept> [--play-log <all|important|none>] "
           "[--script <javascript-file>] [--capture <path>] [--agent-socket <path>] [--tui <on|off>] [--capture-payload <full|metadata>] [--capture-direction <both|c2s|s2c>] "
           "[--capture-packets <all|id,id,...>] [--capture-max-bytes <bytes; 0=unlimited, default=67108864>] "
           "<listen-address> <listen-port> <target-address> <target-port>\n"
           "First connection: F11 Settings, enter Server address and Server port, then Home > Start.\n"
           "Enter the Join from Minecraft address shown on Home in Minecraft Direct Connection. Home > Setup help explains the Java agent.\n"
           "Mutation inspection: m1tmc inspect-mutations <path> [case-index]\nScript validation: m1tmc script-check <path>\n"
           "Saved campaigns: m1tmc inspect-campaign --help | m1tmc compare-campaigns --help | m1tmc inspect-campaign-settings --help\n"
           "Schema coverage: m1tmc protocol-coverage --help\nOffline inspection: m1tmc inspect-capture --help\n"
           "Packet comparison: m1tmc compare-packets --help\nSaved fingerprints: m1tmc inspect-fingerprint --help | m1tmc compare-fingerprints --help";
}

}
