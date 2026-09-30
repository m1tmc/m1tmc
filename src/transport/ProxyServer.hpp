#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include "auth/MinecraftSession.hpp"
#include "transport/ProxyMode.hpp"
#include "transport/UpstreamTarget.hpp"
#include "transport/PlayLogMode.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "agent/AgentKeyStore.hpp"
#include "protocol/play/PlayPacketTransformConfig.hpp"

#include <memory>

namespace m1tmc {

class ProxyServer {
public:
    ProxyServer(
    boost::asio::io_context& input_output_context,
    const boost::asio::ip::tcp::endpoint& listen_endpoint,
    UpstreamTarget upstream_target,
    ProxyMode proxy_mode,
    PlayLogMode play_log_mode,
    PlayPacketTransformConfig play_packet_transform_config,
    std::shared_ptr<const MinecraftSession> minecraft_session,
    std::shared_ptr<PlayPacketCaptureWriter> play_packet_capture_writer,
    std::shared_ptr<AgentKeyStore> agent_key_store
);
    void start();

private:
    void accept_client();

    boost::asio::io_context& input_output_context;
    boost::asio::ip::tcp::acceptor acceptor;
    UpstreamTarget upstream_target;
    ProxyMode proxy_mode;
    PlayLogMode play_log_mode;
    PlayPacketTransformConfig play_packet_transform_config;
    std::shared_ptr<const MinecraftSession> minecraft_session;
    std::shared_ptr<PlayPacketCaptureWriter> play_packet_capture_writer;
    std::shared_ptr<AgentKeyStore> agent_key_store;
};

}
