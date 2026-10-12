#pragma once

#include "control/PacketHistory.hpp"
#include "control/SessionSnapshot.hpp"

#include <functional>
#include <map>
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
    bool set_name_filter(std::string_view text);
    bool set_size_filter(std::string_view text);
    void cycle_origin();
    void hide_selected_type();
    bool set_exclusions(std::string_view text);
    std::string exclusions_text() const;
    void clear_filters();
    void toggle_bookmark();
    void toggle_bookmarks();
    std::vector<std::string> status_lines() const;
    bool bookmarks_only = false;
    std::vector<std::string> render(std::size_t columns, std::size_t rows) const;

    std::vector<SessionSnapshot> sessions;
    std::optional<std::uint64_t> session;
    PacketHistorySnapshot history;
    PacketHistoryFilter filter;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    bool paused = false;
    std::string message;

private:
    struct BookmarkKey {
        std::uint64_t session;
        std::uint64_t sequence;
        bool operator<(const BookmarkKey& other) const;
    };

    const SessionSnapshot* find_session(std::uint64_t number) const;
    std::string packet_row(const PacketHistoryEntry& entry, bool current) const;
    std::vector<std::string> packet_details(std::size_t width) const;
    void reset_view();
    void refresh_bookmarks();
    bool is_bookmarked(std::uint64_t sequence) const;
    std::map<BookmarkKey, PacketHistoryEntry> bookmarks;
    std::size_t bookmark_bytes = 0;
};

std::string terminal_text(std::string_view text, std::size_t maximum);
std::vector<std::string> wrap_terminal_lines(std::string_view text, std::size_t width);

}
