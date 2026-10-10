#include "app/ProxyOptions.hpp"

#include <boost/asio/ip/address.hpp>
#include <charconv>

namespace m1tmc {

using std::expected;
using std::optional;
using std::span;
using std::string;
using std::string_view;
using std::uint16_t;
using std::unexpected;
using std::filesystem::path;

namespace {

optional<uint16_t> parse_port(string_view text) {
    unsigned value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !value || value > 65535) return {};
    return static_cast<uint16_t>(value);
}

expected<void, string> apply_proxy_option(ProxyOptions& options, string_view option, string_view value) {
    if (option == "--play-log") {
        if (value == "all") options.play_log = PlayLogMode::All;
        else if (value == "important") options.play_log = PlayLogMode::Important;
        else if (value == "none") options.play_log = PlayLogMode::None;
        else return unexpected("Play log mode must be all, important or none.");
    } else if (option == "--tui") {
        if (value != "on" && value != "off") return unexpected("TUI must be on or off.");
        options.tui = value == "on";
    } else if (option == "--capture") {
        options.capture_path = path(value);
    } else if (option.starts_with("--capture-")) {
        return apply_capture_option(options.capture, option, value);
    } else if (option == "--agent-socket") {
        options.agent_socket = path(value);
    } else if (option == "--force-difficulty") {
        if (value == "peaceful") options.transforms.forced_difficulty = Difficulty::Peaceful;
        else if (value == "easy") options.transforms.forced_difficulty = Difficulty::Easy;
        else if (value == "normal") options.transforms.forced_difficulty = Difficulty::Normal;
        else if (value == "hard") options.transforms.forced_difficulty = Difficulty::Hard;
        else return unexpected("Forced difficulty must be peaceful, easy, normal or hard.");
    } else if (option == "--force-held-slot") {
        unsigned slot = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), slot);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || slot > 8) {
            return unexpected("Forced held item slot must be an integer between 0 and 8.");
        }
        options.transforms.forced_held_item_slot = static_cast<uint16_t>(slot);
    } else return unexpected("Unknown option: " + string(option));
    return {};
}

}

expected<ProxyOptions, string> parse_proxy_options(span<const string_view> arguments) {
    if (arguments.size() < 6 || arguments[0] != "--mode") return unexpected(string(proxy_usage()));
    ProxyOptions options;
    if (arguments[1] == "relay") options.mode = ProxyMode::Relay;
    else if (arguments[1] == "offline-intercept") options.mode = ProxyMode::OfflineIntercept;
    else if (arguments[1] == "agent-intercept") options.mode = ProxyMode::AgentIntercept;
    else return unexpected("Mode must be relay, offline-intercept or agent-intercept.");
    const auto endpoints = arguments.size() - 4;
    bool capture_options_set = false;
    for (std::size_t index = 2; index < endpoints; index += 2) {
        if (index + 1 == endpoints) return unexpected("Proxy option is missing its value.");
        const auto applied = apply_proxy_option(options, arguments[index], arguments[index + 1]);
        if (!applied) return unexpected(applied.error());
        if (arguments[index].starts_with("--capture-")) capture_options_set = true;
    }
    if (options.mode == ProxyMode::AgentIntercept && !options.agent_socket) return unexpected("Agent interception requires --agent-socket.");
    if (capture_options_set && !options.capture_path) return unexpected("Capture options require --capture <path>.");
    if (options.tui && options.mode != ProxyMode::AgentIntercept) return unexpected("TUI requires agent-intercept mode.");
    if (options.tui) options.play_log = PlayLogMode::None;
    const auto listen_port = parse_port(arguments[endpoints + 1]);
    const auto target_port = parse_port(arguments[endpoints + 3]);
    if (!listen_port || !target_port) return unexpected("Ports must be integers between 1 and 65535.");
    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(arguments[endpoints], error);
    if (error) return unexpected("Listen address must be a valid IP address.");
    options.listen = {address, *listen_port};
    options.target_host = arguments[endpoints + 2];
    options.target_port = *target_port;
    return options;
}

string_view proxy_usage() {
    return "Usage: m1tmc --mode <relay|offline-intercept|agent-intercept> [--play-log <all|important|none>] "
           "[--capture <path>] [--agent-socket <path>] [--force-difficulty <peaceful|easy|normal|hard>] "
           "[--force-held-slot <0-8>] [--tui <on|off>] [--capture-payload <full|metadata>] [--capture-direction <both|c2s|s2c>] "
           "[--capture-packets <all|id,id,...>] [--capture-max-bytes <bytes; 0=unlimited, default=67108864>] "
           "<listen-address> <listen-port> <target-address> <target-port>\n"
           "Mutation inspection: m1tmc inspect-mutations <path> [case-index]\nScript validation: m1tmc script-check <path>\n"
           "Schema coverage: m1tmc protocol-coverage --help\nOffline inspection: m1tmc inspect-capture --help\n"
           "Packet comparison: m1tmc compare-packets --help\nSaved fingerprints: m1tmc inspect-fingerprint --help | m1tmc compare-fingerprints --help";
}

}
