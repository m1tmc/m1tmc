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

expected<Difficulty, string> parse_forced_difficulty(string_view value) {
    if (value == "peaceful") {
        return Difficulty::Peaceful;
    }
    if (value == "easy") {
        return Difficulty::Easy;
    }
    if (value == "normal") {
        return Difficulty::Normal;
    }
    if (value == "hard") {
        return Difficulty::Hard;
    }
    return unexpected("Forced difficulty must be peaceful, easy, normal or hard.");
}

expected<uint16_t, string> parse_forced_held_slot(string_view value) {
    unsigned slot = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), slot);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || slot > 8) {
        return unexpected("Forced held item slot must be an integer between 0 and 8.");
    }
    return static_cast<uint16_t>(slot);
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
        options.capture_path = path(value);
    } else if (option.starts_with("--capture-")) {
        return apply_capture_option(options.capture, option, value);
    } else if (option == "--agent-socket") {
        options.agent_socket = path(value);
    } else if (option == "--force-difficulty") {
        const auto difficulty = parse_forced_difficulty(value);
        if (!difficulty) {
            return unexpected(difficulty.error());
        }
        options.transforms.forced_difficulty = *difficulty;
    } else if (option == "--force-held-slot") {
        const auto slot = parse_forced_held_slot(value);
        if (!slot) {
            return unexpected(slot.error());
        }
        options.transforms.forced_held_item_slot = *slot;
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
    if (options.tui && options.mode != ProxyMode::AgentIntercept) {
        return unexpected("TUI requires agent-intercept mode.");
    }
    return {};
}

expected<void, string> set_proxy_endpoints(ProxyOptions& options, span<const string_view> endpoints) {
    const auto listen_port = parse_port(endpoints[1]);
    const auto target_port = parse_port(endpoints[3]);
    if (!listen_port || !target_port) {
        return unexpected("Ports must be integers between 1 and 65535.");
    }
    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(endpoints[0], error);
    if (error) {
        return unexpected("Listen address must be a valid IP address.");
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
    return "Usage: m1tmc --mode <relay|offline-intercept|agent-intercept> [--play-log <all|important|none>] "
           "[--capture <path>] [--agent-socket <path>] [--force-difficulty <peaceful|easy|normal|hard>] "
           "[--force-held-slot <0-8>] [--tui <on|off>] [--capture-payload <full|metadata>] [--capture-direction <both|c2s|s2c>] "
           "[--capture-packets <all|id,id,...>] [--capture-max-bytes <bytes; 0=unlimited, default=67108864>] "
           "<listen-address> <listen-port> <target-address> <target-port>\n"
           "Mutation inspection: m1tmc inspect-mutations <path> [case-index]\nScript validation: m1tmc script-check <path>\n"
           "Saved campaigns: m1tmc inspect-campaign --help | m1tmc compare-campaigns --help | m1tmc inspect-campaign-settings --help\n"
           "Schema coverage: m1tmc protocol-coverage --help\nOffline inspection: m1tmc inspect-capture --help\n"
           "Packet comparison: m1tmc compare-packets --help\nSaved fingerprints: m1tmc inspect-fingerprint --help | m1tmc compare-fingerprints --help";
}

}
