#include "transport/ProxyServer.hpp"
#include "auth/MinecraftSession.hpp"
#include "auth/MinecraftAuthenticator.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/error_code.hpp>

#include <charconv>
#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <string_view>
#include <memory>
#include <cstdlib>
#include <utility>

namespace {

using boost::asio::io_context;
using boost::asio::ip::make_address;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::ProxyServer;
using std::cerr;
using std::errc;
using std::exception;
using std::from_chars;
using std::nullopt;
using std::optional;
using std::string_view;
using std::uint16_t;
using m1tmc::MinecraftSession;
using std::make_shared;
using m1tmc::authenticate_minecraft_account;
using m1tmc::get_minecraft_authentication_error_message;
using std::move;
using std::cout;

constexpr int EXPECTED_ARGUMENT_COUNT = 5;

optional<uint16_t> parse_port(string_view port_text) {
    unsigned int parsed_port = 0;
    const auto parse_result = from_chars(port_text.data(), port_text.data() + port_text.size(), parsed_port);

    if (parse_result.ec != errc{} || parse_result.ptr != port_text.data() + port_text.size() || parsed_port == 0 || parsed_port > 65'535) {
        return nullopt;
    }

    return static_cast<uint16_t>(parsed_port);
}

}

int main(int argument_count, char* argument_values[]) {
    if (argument_count != EXPECTED_ARGUMENT_COUNT) {
        cerr << "Usage: m1tmc <listen-address> <listen-port> <target-address> <target-port>\n";
        return 1;
    }

    const auto listen_port = parse_port(argument_values[2]);
    const auto target_port = parse_port(argument_values[4]);

    if (!listen_port || !target_port) {
        cerr << "Ports must be integers between 1 and 65535.\n";
        return 1;
    }

    error_code listen_address_error;
    error_code target_address_error;

    const auto listen_address = make_address(argument_values[1], listen_address_error);
    const auto target_address = make_address(argument_values[3], target_address_error);

    if (listen_address_error || target_address_error) {
        cerr << "Listen and target addresses must be valid IP addresses.\n";
        return 1;
    }

    try {
        io_context input_output_context;

        const char* microsoft_client_identifier = std::getenv("M1TMC_MICROSOFT_CLIENT_ID");

        if (microsoft_client_identifier == nullptr || *microsoft_client_identifier == '\0') {
            cerr << "M1TMC_MICROSOFT_CLIENT_ID is not set.\n";
            return 1;
        }

        auto minecraft_session = authenticate_minecraft_account(microsoft_client_identifier);

        if (!minecraft_session) {
            cerr << "Minecraft authentication failed: " << get_minecraft_authentication_error_message(minecraft_session.error()) << '\n';
            return 1;
        }

        cout << "Authenticated as " << minecraft_session->profile_name << ".\n";

        auto shared_minecraft_session = make_shared<const MinecraftSession>(move(*minecraft_session));
        ProxyServer proxy_server(input_output_context, tcp::endpoint(listen_address, *listen_port), tcp::endpoint(target_address, *target_port), move(shared_minecraft_session));
        proxy_server.start();

        input_output_context.run();
    } catch (const exception& exception) {
        cerr << "m1tmc could not start: " << exception.what() << '\n';
        return 1;
    }

    return 0;
}
