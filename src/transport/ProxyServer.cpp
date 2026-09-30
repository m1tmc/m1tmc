#include "transport/ProxyServer.hpp"
#include "transport/ProxySession.hpp"

#include <iostream>
#include <memory>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::io_context;
using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::make_shared;
using std::move;
using std::osyncstream;

ProxyServer::ProxyServer(
    io_context& input_output_context,
    const tcp::endpoint& listen_endpoint,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayLogMode play_log_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketCaptureWriter> play_packet_capture_writer,
    std::shared_ptr<AgentKeyStore> agent_key_store
) : input_output_context(input_output_context),
      acceptor(input_output_context, listen_endpoint),
      upstream_target(move(upstream_target)),
      proxy_mode(proxy_mode),
      play_log_mode(play_log_mode),
      play_packet_transform_config(move(play_packet_transform_config)),
      minecraft_session(move(minecraft_session)),
      play_packet_capture_writer(move(play_packet_capture_writer)),
      agent_key_store(move(agent_key_store)) {}

void ProxyServer::start() {
    osyncstream(cout) << "Listening on " << acceptor.local_endpoint().address().to_string() << ':' << acceptor.local_endpoint().port() << '\n';
    osyncstream(cout) << "Forwarding to " << upstream_target.host << ':' << upstream_target.port << " (" << upstream_target.endpoint.address().to_string() << ':' << upstream_target.endpoint.port() << ")\n";

    accept_client();
}

void ProxyServer::accept_client() {
    auto client_socket = make_shared<tcp::socket>(input_output_context);

    acceptor.async_accept(*client_socket, [this, client_socket](const error_code& error) {
        if (error) {
            osyncstream(cout) << "Client accept failed: " << error.message() << '\n';
            accept_client();
            return;
        }

        error_code endpoint_error;
        const auto client_endpoint = client_socket->remote_endpoint(endpoint_error);

        if (!endpoint_error) {
            osyncstream(cout) << "Client connected from " << client_endpoint.address().to_string() << ':' << client_endpoint.port() << '\n';
        }

        auto current_session = make_shared<ProxySession>(
            move(*client_socket),
            input_output_context,
            upstream_target,
            proxy_mode,
            play_log_mode,
            play_packet_transform_config,
            minecraft_session,
            play_packet_capture_writer,
            agent_key_store
        );
        current_session->connect_to_server();

        accept_client();
    });
}

}
