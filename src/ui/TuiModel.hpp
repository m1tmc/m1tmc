#pragma once

#include "control/PacketHistory.hpp"
#include "control/SessionSnapshot.hpp"

#include <functional>
#include <string_view>

namespace m1tmc {

using HistorySnapshotReader = std::function<PacketHistorySnapshot(std::uint64_t, const PacketHistoryFilter&)>;

class TuiModel {
public:
    void refresh(std::vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history);
    void next_session();
    void move_selection(int offset);
    void toggle_pause();
    void scroll_detail(int offset);
    void cycle_direction();
    bool set_packet_filter(std::string_view text);
    std::vector<std::string> render(std::size_t columns, std::size_t rows, const std::vector<std::string>& logs) const;

    std::vector<SessionSnapshot> sessions;
    std::optional<std::uint64_t> session;
    PacketHistorySnapshot history;
    PacketHistoryFilter filter;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    bool paused = false;
    std::string message;

private:
    void reset_view();
};

std::string terminal_text(std::string_view text, std::size_t maximum);

}
