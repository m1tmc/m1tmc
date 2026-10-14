#pragma once

#include "app/ProxyOptions.hpp"
#include "app/ProxySettings.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "capture/PlayPacketCaptureWriter.hpp"
#include "control/ExperimentRunner.hpp"
#include "control/PacketCampaign.hpp"
#include "transport/ProxyServer.hpp"
#include "ui/TerminalUi.hpp"

#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>

namespace m1tmc {

class ProxyApplication {
public:
    explicit ProxyApplication(ProxyOptions options);
    ~ProxyApplication();
    ProxyApplication(const ProxyApplication&) = delete;
    ProxyApplication& operator=(const ProxyApplication&) = delete;
    void run();
    void run_interactive(ProxySettings settings, const std::filesystem::path& settings_file, std::string message = {});

private:
    UpstreamTarget resolve_target();
    void start_capture();
    void start_agent();
    void start_events();
    void start_ui(ProxyConnectionAccess connection = {});
    std::expected<void, std::string> begin_start(const ProxySettings& settings);
    void handle_resolved_target(const boost::system::error_code& error, const boost::asio::ip::tcp::resolver::results_type& targets, std::uint64_t generation);
    void finish_start(const UpstreamTarget& target);
    void cancel_startup();
    void stop_proxy();
    void start_experiments();
    ScriptWorkspaceAccess script_workspace();
    DraftWorkspaceAccess draft_workspace();
    InterceptionWorkspaceAccess interception_workspace();
    void configure_research_workspaces(const std::filesystem::path& script_directory);
    void shutdown();
    std::vector<std::string> status_lines() const;

    boost::asio::io_context context;
    ProxyOptions options;
    std::shared_ptr<PlayPacketCaptureWriter> capture;
    std::shared_ptr<AgentKeyStore> keys;
    std::shared_ptr<boost::asio::steady_timer> agent_key_deadline;
    std::unique_ptr<AgentKeyReceiver> agent;
    std::shared_ptr<PlayPacketEventDispatcher> events;
    std::unique_ptr<ProxyServer> proxy;
    std::vector<std::string> script_trace;
    std::unique_ptr<ExperimentRunner> experiment;
    std::unique_ptr<PacketCampaignRunner> campaign;
    std::unique_ptr<TerminalUi> tui;
    boost::asio::signal_set signals;
    std::unique_ptr<boost::asio::ip::tcp::resolver> resolver;
    std::unique_ptr<boost::asio::steady_timer> startup_deadline;
    ProxyConnectionSnapshot connection_status;
    std::uint64_t startup_generation = 0;
    bool stopped = false;
};

}
