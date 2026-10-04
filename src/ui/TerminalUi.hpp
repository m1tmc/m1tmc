#pragma once

#include "ui/TuiModel.hpp"
#include "ui/TuiRepeater.hpp"
#include "ui/TuiInterception.hpp"
#include <boost/asio/io_context.hpp>

#include <memory>

namespace m1tmc {

class TerminalUi {
public:
    using StatusReader = std::function<std::vector<std::string>()>;
    using SessionReader = std::function<std::vector<SessionSnapshot>()>;
    TerminalUi(boost::asio::io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts = {}, StatusReader status = {}, InterceptionWorkspaceAccess interception = {});
    ~TerminalUi();
    void start();
    void stop();
    static bool supported();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
