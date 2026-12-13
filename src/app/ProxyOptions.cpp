// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyOptions.hpp"

#include "platform/Files.hpp"
#include "ui/localization/Localization.hpp"

#include <boost/asio/ip/address.hpp>

#include <algorithm>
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
constexpr uint16_t DEFAULT_MINECRAFT_PORT = 25565;

optional<uint16_t> parse_port(string_view text) {
    if (text.empty()) {
        return nullopt;
    }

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
    } else if (option == "--allow-outputs") {
        options.access_path = path(u8string(value.begin(), value.end()));
    } else if (option == "--program") {
        options.program_path = path(u8string(value.begin(), value.end()));
    } else if (option == "--inputs") {
        options.inputs_path = path(u8string(value.begin(), value.end()));
    } else if (option == "--session") {
        constexpr size_t maximum_sessions = 16;
        std::uint64_t number = 0;
        const auto result = std::from_chars(value.data(), value.data() + value.size(), number);

        if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || !number) {
            return unexpected("Choose a positive session number.");
        }

        if (options.program_sessions.size() >= maximum_sessions || !options.program_sessions.insert(number).second) {
            return unexpected("Choose up to 16 distinct session numbers.");
        }
    } else if (option.starts_with("--capture-")) {
        return apply_capture_option(options.capture, option, value);
    } else if (option == "--agent-socket") {
        if (value.empty()) {
            return unexpected(community_messages().text("cli.options.agent_socket"));
        }

        options.agent_socket = path(u8string(value.begin(), value.end()));
    } else {
        return unexpected(community_messages().text("cli.options.unknown", {{"option", option}}));
    }

    return {};
}

expected<void, string> set_destination(ProxyOptions& options, string_view destination, string_view default_port, optional<string_view> explicit_port) {
    if (destination.empty() || destination.find_first_of("/\\") != string_view::npos ||
        std::ranges::any_of(destination, [](unsigned char character) { return character <= ' ' || character == 127; })) {
        return unexpected(community_messages().text("cli.options.server_address"));
    }

    auto host = destination;
    optional<string_view> embedded_port;
    const bool bracketed = destination.front() == '[';
    const auto colon = destination.find(':');

    if (bracketed) {
        const auto close = destination.find(']');
        if (close == string_view::npos || close == 1) {
            return unexpected(community_messages().text("cli.options.server_ipv6"));
        }

        host = destination.substr(1, close - 1);
        const auto suffix = destination.substr(close + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':') {
                return unexpected(community_messages().text("cli.options.server_ipv6"));
            }

            embedded_port = suffix.substr(1);
        }
    } else if (colon != string_view::npos && colon == destination.rfind(':')) {
        host = destination.substr(0, colon);
        embedded_port = destination.substr(colon + 1);
    }

    if (host.empty() || host.find_first_of("[]") != string_view::npos) {
        return unexpected(community_messages().text("cli.options.server_address"));
    }

    if (bracketed || host.find(':') != string_view::npos) {
        boost::system::error_code error;
        const auto address = boost::asio::ip::make_address(host, error);
        if (error || !address.is_v6()) {
            return unexpected(community_messages().text("cli.options.server_ipv6"));
        }
    }

    const auto fallback = default_port.empty() ? optional<uint16_t>{DEFAULT_MINECRAFT_PORT} : parse_port(default_port);
    const auto embedded = embedded_port ? parse_port(*embedded_port) : fallback;
    const auto port = explicit_port ? parse_port(*explicit_port) : embedded;

    if (!fallback || !embedded || !port) {
        return unexpected(community_messages().text("cli.options.server_port"));
    }

    options.target_host = host;
    options.target_port = *port;

    return {};
}

expected<void, string> set_proxy_endpoints(ProxyOptions& options, span<const string_view> endpoints, string_view default_target_port) {
    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(endpoints[0], error);

    if (error) {
        return unexpected(community_messages().text("cli.options.listen_address"));
    }

    options.automatic_listen_port = endpoints[1] == "auto";
    const auto listen_port = options.automatic_listen_port ? optional<uint16_t>{DEFAULT_MINECRAFT_PORT} : parse_port(endpoints[1]);

    if (!listen_port) {
        return unexpected(community_messages().text("cli.options.listen_port"));
    }

    options.listen = {address, *listen_port};

    const auto override_port = endpoints.size() == 4 ? optional<string_view>{endpoints[3]} : nullopt;
    return set_destination(options, endpoints[2], default_target_port, override_port);
}

}

expected<ProxyOptions, string> parse_proxy_options(span<const string_view> arguments, string_view default_target_port) {
    if (arguments.size() < 5 || arguments[0] != "--mode") {
        return unexpected(string(proxy_usage()));
    }

    const auto mode = parse_proxy_mode(arguments[1]);

    if (!mode) {
        return unexpected(mode.error());
    }

    ProxyOptions options;
    options.mode = *mode;
    size_t endpoint_offset = 2;
    bool capture_options_set = false;

    for (; endpoint_offset < arguments.size() && arguments[endpoint_offset].starts_with("--"); endpoint_offset += 2) {
        if (arguments.size() - endpoint_offset < 5) {
            return unexpected(community_messages().text("cli.options.missing_value"));
        }

        const auto option = arguments[endpoint_offset];
        const auto applied = apply_proxy_option(options, option, arguments[endpoint_offset + 1]);

        if (!applied) {
            return unexpected(applied.error());
        }

        if (option.starts_with("--capture-")) {
            capture_options_set = true;
        }
    }

    if (options.program_path.has_value() != !options.program_sessions.empty() || (options.inputs_path && !options.program_path)) {
        return unexpected("Use --program with --session and optional --inputs.");
    }

    if (options.mode == ProxyMode::AgentIntercept && !options.agent_socket) {
        auto socket = default_agent_socket();
        if (socket.empty()) {
            return unexpected(community_messages().text("cli.options.agent_socket"));
        }

        options.agent_socket = std::move(socket);
    }
    if (capture_options_set && !options.capture_path) {
        return unexpected(community_messages().text("cli.options.capture_required"));
    }

    const auto endpoints = arguments.subspan(endpoint_offset);
    if (endpoints.size() != 3 && endpoints.size() != 4) {
        return unexpected(proxy_usage());
    }

    const auto applied = set_proxy_endpoints(options, endpoints, default_target_port);
    if (!applied) {
        return unexpected(applied.error());
    }

    return options;
}

string proxy_usage() {
    return community_messages().text("cli.help");
}

}
