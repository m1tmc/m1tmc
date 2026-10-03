#pragma once

#include "ui/TuiModel.hpp"
#include "ui/TuiRepeater.hpp"
#include <boost/asio/io_context.hpp>

#include <memory>

namespace m1tmc {

class TerminalUi {
public:
    using SessionReader = std::function<std::vector<SessionSnapshot>()>;
    TerminalUi(boost::asio::io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts = {});
    ~TerminalUi();
    void start();
    void stop();
    static bool supported();

private:
    struct State;
    std::shared_ptr<State> state;
};

}
