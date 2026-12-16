// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ProxyConnection.hpp"
#include "ui/TuiModel.hpp"
#include "ui/workspaces/TuiEntities.hpp"
#include "ui/workspaces/TuiFingerprint.hpp"
#include "ui/workspaces/TuiInterception.hpp"
#include "ui/workspaces/TuiPacketTesting.hpp"
#include "ui/workspaces/TuiRepeater.hpp"
#include "ui/workspaces/TuiScripts.hpp"

#include <boost/asio/io_context.hpp>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct TerminalView {
    std::function<bool(unsigned char)> key;
    std::function<void(unsigned char)> paste;
    std::function<void()> back;
    std::function<void(int)> navigate;
    std::function<std::string(std::size_t, std::size_t)> render;
    std::function<void(std::string_view)> escape;
    std::function<bool()> closed = {};
};

class TerminalUi {
public:
    using StatusReader = std::function<std::vector<ConnectionStatusLine>()>;
    using SessionReader = std::function<std::vector<SessionSnapshot>()>;

    TerminalUi(boost::asio::io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts = {}, StatusReader status = {}, InterceptionWorkspaceAccess interception = {}, ScriptWorkspaceAccess scripts = {}, ProxyConnectionAccess connection = {});
    TerminalUi(boost::asio::io_context& context, TerminalView view);
    ~TerminalUi();

    static bool supported();
    void start();
    void stop();
    void show_progress(std::string_view message);

    void set_entity_workspace(EntityWorkspaceAccess access);
    void set_fingerprint_workspace(FingerprintWorkspaceAccess access);
    void set_packet_testing(PacketVariationWorkspaceAccess access, std::filesystem::path script_directory = {});
    void reset_workspaces();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
