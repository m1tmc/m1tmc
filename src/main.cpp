#include "auth/MinecraftAuthenticator.hpp"
#include "auth/MinecraftSession.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/ProxyServer.hpp"
#include "transport/ProxyPolicy.hpp"
#include "transport/UpstreamTarget.hpp"
#include "transport/PlayLogMode.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/error_code.hpp>

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace {

using boost::asio::io_context;
using boost::asio::ip::make_address;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::authenticate_minecraft_account;
using m1tmc::get_minecraft_authentication_error_message;
using m1tmc::MinecraftSession;
using m1tmc::ProxyMode;
using m1tmc::ProxyServer;
using std::cerr;
using std::cout;
using std::errc;
using std::exception;
using std::from_chars;
using std::make_shared;
using std::move;
using std::nullopt;
using std::optional;
using std::shared_ptr;
using std::string_view;
using std::uint16_t;
using m1tmc::requires_minecraft_authentication;
using m1tmc::UpstreamTarget;
using m1tmc::PlayLogMode;

constexpr int ARGUMENT_COUNT_WITH_DEFAULT_PLAY_LOG = 7;
constexpr int ARGUMENT_COUNT_WITH_PLAY_LOG = 9;

optional<uint16_t> parse_port(string_view port_text) {
    unsigned int parsed_port = 0;
    const auto parse_result = from_chars(port_text.data(), port_text.data() + port_text.size(), parsed_port);

    if (parse_result.ec != errc{} || parse_result.ptr != port_text.data() + port_text.size() || parsed_port == 0 || parsed_port > 65'535) {
        return nullopt;
    }

    return static_cast<uint16_t>(parsed_port);
}

optional<ProxyMode> parse_proxy_mode(string_view mode_text) {
    if (mode_text == "relay") {
        return ProxyMode::Relay;
    }

    if (mode_text == "offline-intercept") {
        return ProxyMode::OfflineIntercept;
    }

    if (mode_text == "online-intercept") {
        return ProxyMode::OnlineIntercept;
    }

    return nullopt;
}

optional<PlayLogMode> parse_play_log_mode(string_view mode_text) {
    if (mode_text == "all") {
        return PlayLogMode::All;
    }

    if (mode_text == "important") {
        return PlayLogMode::Important;
    }

    if (mode_text == "none") {
        return PlayLogMode::None;
    }

    return nullopt;
}

}

int main(int argument_count, char* argument_values[]) {
    const bool has_play_log_option = argument_count == ARGUMENT_COUNT_WITH_PLAY_LOG;

    if ((argument_count != ARGUMENT_COUNT_WITH_DEFAULT_PLAY_LOG &&
         argument_count != ARGUMENT_COUNT_WITH_PLAY_LOG) ||
        string_view(argument_values[1]) != "--mode") {
        cerr << "Usage: m1tmc --mode <relay|offline-intercept|online-intercept> " << "[--play-log <all|important|none>] " << "<listen-address> <listen-port> <target-address> <target-port>\n";
        return 1;
    }

    const auto proxy_mode = parse_proxy_mode(argument_values[2]);

    if (!proxy_mode) {
        cerr << "Mode must be relay, offline-intercept or online-intercept.\n";
        return 1;
    }

    PlayLogMode play_log_mode = PlayLogMode::All;
    int endpoint_argument_index = 3;

    if (has_play_log_option) {
        if (string_view(argument_values[3]) != "--play-log") {
            cerr << "Expected --play-log before the endpoint arguments.\n";
            return 1;
        }

        const auto parsed_play_log_mode = parse_play_log_mode(argument_values[4]);

        if (!parsed_play_log_mode) {
            cerr << "Play log mode must be all, important or none.\n";
            return 1;
        }

        play_log_mode = *parsed_play_log_mode;
        endpoint_argument_index = 5;
    }

    const char* listen_address_text = argument_values[endpoint_argument_index];
    const char* listen_port_text = argument_values[endpoint_argument_index + 1];
    const char* target_address_text = argument_values[endpoint_argument_index + 2];
    const char* target_port_text = argument_values[endpoint_argument_index + 3];

    const auto listen_port = parse_port(listen_port_text);
    const auto target_port = parse_port(target_port_text);

    if (!listen_port || !target_port) {
        cerr << "Ports must be integers between 1 and 65535.\n";
        return 1;
    }

    error_code listen_address_error;
    const auto listen_address = make_address(listen_address_text, listen_address_error);

    if (listen_address_error) {
        cerr << "Listen address must be a valid IP address.\n";
        return 1;
    }

    try {
        io_context input_output_context;
        tcp::resolver target_resolver(input_output_context);
        error_code target_resolution_error;
        const auto resolved_targets = target_resolver.resolve(target_address_text, target_port_text, target_resolution_error);

        if (target_resolution_error || resolved_targets.empty()) {
            cerr << "Could not resolve target host " << target_address_text << ':' << *target_port << ".\n";
            return 1;
        }

        const tcp::endpoint target_endpoint = resolved_targets.begin()->endpoint();
        const UpstreamTarget upstream_target{target_address_text, *target_port, target_endpoint};
        
        shared_ptr<const MinecraftSession> minecraft_session;

        if (requires_minecraft_authentication(*proxy_mode)) {
            const char* microsoft_client_identifier = std::getenv("M1TMC_MICROSOFT_CLIENT_ID");

            if (microsoft_client_identifier == nullptr || *microsoft_client_identifier == '\0') {
                cerr << "M1TMC_MICROSOFT_CLIENT_ID is not set.\n";
                return 1;
            }

            auto authentication_result = authenticate_minecraft_account(microsoft_client_identifier);

            if (!authentication_result) {
                cerr << "Minecraft authentication failed: " << get_minecraft_authentication_error_message(authentication_result.error()) << '\n';
                return 1;
            }

            cout << "Authenticated as " << authentication_result->profile_name << ".\n";
            minecraft_session = make_shared<const MinecraftSession>(move(*authentication_result));
        }

        ProxyServer proxy_server(input_output_context, tcp::endpoint(listen_address, *listen_port), upstream_target, *proxy_mode, play_log_mode, move(minecraft_session));
        proxy_server.start();
        input_output_context.run();
    } catch (const exception& exception) {
        cerr << "m1tmc could not start: " << exception.what() << '\n';
        return 1;
    }

    return 0;
}
