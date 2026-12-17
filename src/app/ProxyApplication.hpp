// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "app/ConnectionService.hpp"
#include "ui/terminal/TerminalUi.hpp"

#include <boost/asio/signal_set.hpp>

namespace m1tmc {

class ProxyApplication : private ConnectionService {
public:
    explicit ProxyApplication(ProxyOptions options);
    ~ProxyApplication() override;
    ProxyApplication(const ProxyApplication&) = delete;
    ProxyApplication& operator=(const ProxyApplication&) = delete;

    void run();
    void run_program(std::span<const std::string_view> recordings = {});
    void run_interactive(ProxySettings settings, const std::filesystem::path& settings_file, std::string message = {});

private:
    UpstreamTarget resolve_target();
    void start_ui(ProxyConnectionAccess connection = {});

    ScriptWorkspaceAccess script_workspace();
    DraftWorkspaceAccess draft_workspace();
    InterceptionWorkspaceAccess interception_workspace();
    void configure_research_workspaces(const std::filesystem::path& script_directory);

    void on_started() override;
    void on_stopped() override;
    void bind_program(std::uint64_t number, const PlayPacketEvent* first = nullptr);
    void report_program();

    boost::asio::steady_timer program_timer{context};
    std::string program;
    ProgramInputs arguments;
    ProtocolState program_state = ProtocolState::Play;
    bool observation_program = false;
    std::uint64_t program_run = 0;
    void shutdown();

    std::unique_ptr<TerminalUi> tui;
    boost::asio::signal_set signals;
    bool stopped = false;
};

}
