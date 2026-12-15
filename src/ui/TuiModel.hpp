// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketHistory.hpp"
#include "control/SessionSnapshot.hpp"
#include "ui/components/TuiLayout.hpp"

#include <functional>
#include <map>
#include <string_view>

namespace m1tmc {

using HistorySnapshotReader = std::function<PacketHistorySnapshot(std::uint64_t, const PacketHistoryFilter&)>;

enum class TuiPacketView { Live, Hidden, Watchlist, Catalog };

class TuiModel {
public:
    void refresh(std::vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history, const std::function<bool(const SessionSnapshot&)>& session_filter = {});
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
    void select_packet_view(TuiPacketView view);
    bool back_packet_view();
    bool packet_list_visible() const;
    std::vector<TuiAction> packet_sections() const;
    void watch_selected_type();
    bool set_watches(std::string_view text);
    std::string watches_text() const;
    void remove_selected_type();
    void clear_packet_types();
    void open_watched_type();
    void toggle_bookmark();
    void toggle_bookmarks();
    std::vector<std::string> status_lines() const;
    std::vector<std::string> operational_status() const;
    std::vector<std::string> connection_status() const;
    TuiPage render(std::size_t columns, std::size_t rows) const;

    bool bookmarks_only = false;
    bool filters_visible = false;
    TuiPacketView packet_view = TuiPacketView::Live;
    std::vector<SessionSnapshot> sessions;
    std::optional<std::uint64_t> session;
    PacketHistorySnapshot history;
    PacketHistoryFilter filter;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
    bool paused = false;
    std::string message;

private:
    static constexpr std::size_t MAXIMUM_SIZE_FILTER_BYTES = 64 * 1024;

    struct BookmarkKey {
        std::uint64_t session;
        std::uint64_t sequence;

        bool operator<(const BookmarkKey& other) const;
    };

    const SessionSnapshot* find_session(std::uint64_t number) const;
    std::string packet_row(const PacketHistoryEntry& entry, bool current, std::size_t sequence_width, std::size_t identifier_width, std::size_t size_width) const;
    TuiPanel packet_details() const;
    std::string size_filter_text() const;
    std::string filter_summary() const;
    std::vector<std::string> filter_details() const;
    TuiPage render_packet_types(std::size_t rows) const;
    std::string type_description(const PacketHistoryExclusion& type) const;
    PacketHistoryFilter display_filter() const;
    void reset_view();
    void refresh_bookmarks();
    bool is_bookmarked(std::uint64_t sequence) const;

    std::map<BookmarkKey, PacketHistoryEntry> bookmarks;
    std::size_t bookmark_bytes = 0;
    std::vector<PacketHistoryExclusion> watches;
    std::size_t selected_type = 0;
    bool watch_traffic = false;
};

}
