// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyOptions.hpp"

#include "ui/localization/Localization.hpp"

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

    if (parsed.ec != std::errc{} ||
        parsed.ptr != text.data() + text.size() ||
        value == 0 ||
        value > MAXIMUM_TCP_PORT) {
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

    return unexpected(community_messages().text("cli.options.mode"));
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

    return unexpected(community_messages().text("cli.options.play_log"));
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
            return unexpected(community_messages().text("cli.options.tui"));
        }

        options.tui = value == "on";
    } else if (option == "--capture") {
        options.capture_path = path(u8string(value.begin(), value.end()));
    } else if (option == "--script") {
        if (value.empty()) {
            return unexpected(community_messages().text("cli.options.script_path"));
        }

        options.script_path = path(u8string(value.begin(), value.end()));
    } else if (option.starts_with("--capture-")) {
        return apply_capture_option(options.capture, option, value);
    } else if (option == "--agent-socket") {
        options.agent_socket = path(u8string(value.begin(), value.end()));
    } else {
        return unexpected(community_messages().text("cli.options.unknown", {{"option", option}}));
    }

    return {};
}

expected<void, string> set_proxy_endpoints(ProxyOptions& options, span<const string_view> endpoints) {
    const auto listen_port = parse_port(endpoints[1]);
    const auto target_port = parse_port(endpoints[3]);

    if (!listen_port) {
        return unexpected(community_messages().text("cli.options.listen_port"));
    }
    if (!target_port) {
        return unexpected(community_messages().text("cli.options.server_port"));
    }

    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(endpoints[0], error);

    if (error) {
        return unexpected(community_messages().text("cli.options.listen_address"));
    }

    const auto host = endpoints[2];

    if (host.empty() || host.find_first_of(" /\\\t\r\n[]") != string_view::npos) {
        return unexpected(community_messages().text("cli.options.server_address"));
    }
    if (host.find(':') != string_view::npos) {
        const auto target_address = boost::asio::ip::make_address(host, error);

        if (error || !target_address.is_v6()) {
            return unexpected(community_messages().text("cli.options.server_ipv6"));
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
            return unexpected(community_messages().text("cli.options.missing_value"));
        }

        const auto applied = apply_proxy_option(options, arguments[index], arguments[index + 1]);

        if (!applied) {
            return unexpected(applied.error());
        }

        if (arguments[index].starts_with("--capture-")) {
            capture_options_set = true;
        }
    }

    if (options.mode == ProxyMode::AgentIntercept && !options.agent_socket) {
        return unexpected(community_messages().text("cli.options.agent_socket"));
    }
    if (capture_options_set && !options.capture_path) {
        return unexpected(community_messages().text("cli.options.capture_required"));
    }

    const auto endpoints = set_proxy_endpoints(options, arguments.subspan(endpoint_offset));

    if (!endpoints) {
        return unexpected(endpoints.error());
    }

    return options;
}

string proxy_usage() {
    return community_messages().text("cli.help");
}

}
