// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiModel.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <charconv>
#include <utility>

namespace m1tmc {

using std::find_if;
using std::int32_t;
using std::min;
using std::size_t;
using std::string_view;
using std::uint64_t;
using std::vector;

namespace {

constexpr long long MAXIMUM_PACKET_DETAIL_LINES = 4096;
constexpr size_t MAXIMUM_NAME_FILTER_CHARACTERS = 64;
constexpr size_t MAXIMUM_PACKET_TYPE_INPUT_CHARACTERS = 1024;
constexpr size_t MAXIMUM_PACKET_TYPES = 32;
constexpr size_t MAXIMUM_BOOKMARKS = 32;
constexpr size_t MAXIMUM_BOOKMARK_PAYLOAD_BYTES = 1024 * 1024;

bool parse_packet_types(string_view text, vector<PacketHistoryExclusion>& types) {
    if (text.size() > MAXIMUM_PACKET_TYPE_INPUT_CHARACTERS) {
        return false;
    }

    vector<PacketHistoryExclusion> excluded;

    if (!text.empty() && text != "all") {
        while (true) {
            const auto comma = text.find(',');
            auto token = text.substr(0, comma);

            while (token.starts_with(' ')) {
                token.remove_prefix(1);
            }

            while (token.ends_with(' ')) {
                token.remove_suffix(1);
            }

            PacketHistoryExclusion item{{}, 0};

            if (token.starts_with("c2s:")) {
                item.direction = PacketDirection::ClientToServer;
                token.remove_prefix(4);
            } else if (token.starts_with("s2c:")) {
                item.direction = PacketDirection::ServerToClient;
                token.remove_prefix(4);
            }

            const bool hexadecimal = token.starts_with("0x") || token.starts_with("0X");

            if (hexadecimal) {
                token.remove_prefix(2);
            }

            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), item.identifier, hexadecimal ? 16 : 10);

            if (
                token.empty() ||
                parsed.ec != std::errc{} ||
                parsed.ptr != token.data() + token.size() ||
                item.identifier < 0) {
                return false;
            }

            if (std::find(excluded.begin(), excluded.end(), item) == excluded.end()) {
                excluded.push_back(item);
            }

            if (excluded.size() > MAXIMUM_PACKET_TYPES) {
                return false;
            }

            if (comma == string_view::npos) {
                break;
            }

            text.remove_prefix(comma + 1);
        }
    }

    types = std::move(excluded);

    return true;
}

}

bool TuiModel::BookmarkKey::operator<(const BookmarkKey& other) const {
    if (session != other.session) {
        return session < other.session;
    }

    return sequence < other.sequence;
}

const SessionSnapshot* TuiModel::find_session(uint64_t number) const {
    for (const SessionSnapshot& active : sessions) {
        if (active.number == number) {
            return &active;
        }
    }

    return nullptr;
}

void TuiModel::reset_view() {
    history = {};
    selected = 0;
    detail_offset = 0;
    paused = false;
}

void TuiModel::refresh(vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history, const std::function<bool(const SessionSnapshot&)>& session_filter) {
    sessions = std::move(active_sessions);

    for (auto bookmark = bookmarks.begin(); bookmark != bookmarks.end();) {
        if (find_session(bookmark->first.session)) {
            ++bookmark;
            continue;
        }

        bookmark_bytes -= bookmark->second.packet.payload.size();
        bookmark = bookmarks.erase(bookmark);
    }

    const auto compatible = [&](const auto& item) {
        if (session_filter) {
            return session_filter(item);
        }

        return item.ready && item.encrypted && item.state == ProtocolState::Play;
    };
    const auto* current = session ? find_session(*session) : nullptr;

    if (!current || (session_filter && !compatible(*current))) {
        const bool closed = session && !current;
        session.reset();
        const auto ready = std::count_if(sessions.begin(), sessions.end(), compatible);

        if (ready == 1) {
            session = std::find_if(sessions.begin(), sessions.end(), compatible)->number;
        } else if (!session_filter && sessions.size() == 1) {
            session = sessions.front().number;
        }

        reset_view();

        if (closed) {
            message = community_messages().text("tui.model.previous_connection_closed_its_displayed_packets_were_released");
        }
    }

    if (!packet_list_visible()) {
        return;
    }

    if (bookmarks_only) {
        refresh_bookmarks();
    } else if (session && !paused) {
        history = read_history(*session, display_filter());
        selected = 0;
        detail_offset = 0;
    }
}

void TuiModel::next_session() {
    if (sessions.empty()) {
        return;
    }

    const SessionSnapshot* current = session ? find_session(*session) : nullptr;
    size_t index = 0;

    if (current) {
        index = (static_cast<size_t>(current - sessions.data()) + 1) % sessions.size();
    }

    session = sessions[index].number;
    reset_view();
    message.clear();
}

void TuiModel::move_selection(int offset) {
    if (!packet_list_visible()) {
        const auto& types = packet_view == TuiPacketView::Hidden ? filter.excluded : watches;
        const auto next = static_cast<long long>(selected_type) + offset;
        selected_type = static_cast<size_t>(std::clamp(next, 0LL, types.empty() ? 0LL : static_cast<long long>(types.size() - 1)));
        detail_offset = 0;
        return;
    }

    paused = true;
    detail_offset = 0;

    if (history.entries.empty()) {
        return;
    }

    const auto next = static_cast<long long>(selected) + offset;
    selected = static_cast<size_t>(std::clamp(next, 0LL, static_cast<long long>(history.entries.size() - 1)));
}

void TuiModel::scroll_detail(int offset) {
    paused = true;
    detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, MAXIMUM_PACKET_DETAIL_LINES));
}

void TuiModel::toggle_pause() {
    if (bookmarks_only || !packet_list_visible()) {
        return;
    }

    paused = !paused;

    if (!paused) {
        selected = 0;
    }
}

void TuiModel::cycle_direction() {
    if (!filter.direction) {
        filter.direction = PacketDirection::ClientToServer;
    } else if (*filter.direction == PacketDirection::ClientToServer) {
        filter.direction = PacketDirection::ServerToClient;
    } else {
        filter.direction.reset();
    }

    reset_view();
}

bool TuiModel::set_packet_filter(string_view text) {
    if (text.empty() || text == "all") {
        filter.identifier.reset();
    } else {
        const bool hexadecimal = text.starts_with("0x") || text.starts_with("0X");

        if (hexadecimal) {
            text.remove_prefix(2);
        }

        int32_t identifier = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), identifier, hexadecimal ? 16 : 10);

        if (
            text.empty() ||
            parsed.ec != std::errc{} ||
            parsed.ptr != text.data() + text.size() ||
            identifier < 0) {
            message = community_messages().text("tui.model.invalid_packet_id_use_decimal_0x_prefixed_hex_or");
            return false;
        }

        filter.identifier = identifier;
    }

    reset_view();
    message.clear();

    return true;
}

bool TuiModel::set_name_filter(string_view text) {
    if (text.size() > MAXIMUM_NAME_FILTER_CHARACTERS || terminal_text(text, text.size()) != text) {
        message = community_messages().text("tui.model.name_filter_must_contain_printable_utf_8_text_within");
        return false;
    }

    filter.name = text;
    reset_view();
    message.clear();

    return true;
}

bool TuiModel::set_size_filter(string_view text) {
    if (text.empty() || text == "all") {
        filter.minimum_bytes.reset();
        filter.maximum_bytes.reset();
    } else {
        const auto separator = text.find(':');
        size_t low = 0;
        size_t high = 0;
        const auto parse = [](string_view value, size_t& number) {
            const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
            return !value.empty() &&
                   result.ec == std::errc{} &&
                   result.ptr == value.data() + value.size() &&
                   number <= MAXIMUM_SIZE_FILTER_BYTES;
        };

        if (
            separator == string_view::npos ||
            !parse(text.substr(0, separator), low) ||
            !parse(text.substr(separator + 1), high) ||
            low > high
        ) {
            message = community_messages().text("tui.model.size_filter_min_max_bytes_0_min_max_65536");
            return false;
        }

        filter.minimum_bytes = low;
        filter.maximum_bytes = high;
    }

    reset_view();
    message.clear();

    return true;
}

void TuiModel::cycle_origin() {
    if (!filter.injected) {
        filter.injected = false;
    } else if (!*filter.injected) {
        filter.injected = true;
    } else {
        filter.injected.reset();
    }

    reset_view();
}

bool TuiModel::set_exclusions(string_view text) {
    if (!parse_packet_types(text, filter.excluded)) {
        message = community_messages().text("tui.model.use_up_to_32_ids_s2c_0x26_c2s_0x1b");
        return false;
    }

    if (packet_view == TuiPacketView::Hidden) {
        selected_type = 0;
    }

    reset_view();
    message = community_messages().text("tui.model.hidden_types_updated_forwarding_and_file_capture_are_unchanged");

    return true;
}

bool TuiModel::set_watches(string_view text) {
    if (!parse_packet_types(text, watches)) {
        message = community_messages().text("tui.model.use_up_to_32_ids_s2c_0x26_c2s_0x1b_2");
        return false;
    }

    selected_type = 0;
    watch_traffic = false;
    reset_view();
    message = community_messages().text("tui.model.watchlist_updated");

    return true;
}

bool TuiModel::packet_list_visible() const {
    return packet_view == TuiPacketView::Live || watch_traffic;
}

void TuiModel::select_packet_view(TuiPacketView view) {
    packet_view = view;
    watch_traffic = false;
    bookmarks_only = false;
    filters_visible = false;
    selected_type = 0;
    reset_view();
    message.clear();
}

bool TuiModel::back_packet_view() {
    if (watch_traffic) {
        watch_traffic = false;
        reset_view();
        message.clear();
        return true;
    }

    if (packet_view != TuiPacketView::Live) {
        select_packet_view(TuiPacketView::Live);
        return true;
    }

    return false;
}

PacketHistoryFilter TuiModel::display_filter() const {
    if (watch_traffic && selected_type < watches.size()) {
        PacketHistoryFilter result;
        result.direction = watches[selected_type].direction;
        result.identifier = watches[selected_type].identifier;
        result.state = ProtocolState::Play;
        return result;
    }

    auto result = filter;

    if (bookmarks_only) {
        result.excluded.clear();
    }

    return result;
}

void TuiModel::watch_selected_type() {
    if (!packet_list_visible() || history.entries.empty() || selected >= history.entries.size()) {
        message = community_messages().text("tui.model.select_a_packet_to_watch_its_type_or_use");
        return;
    }

    const auto& entry = history.entries[selected];
    if (entry.context.state != ProtocolState::Play) {
        message = community_messages().text("tui.model.play_type_required");
        return;
    }

    const PacketHistoryExclusion type{entry.context.direction, entry.packet.identifier};

    if (std::find(watches.begin(), watches.end(), type) != watches.end()) {
        message = community_messages().text("tui.model.this_packet_type_is_already_watched_use_3_to");
        return;
    }

    if (watches.size() >= MAXIMUM_PACKET_TYPES) {
        message = community_messages().text("tui.model.watchlist_limit_reached_32_types_remove_a_type_first");
        return;
    }

    watches.push_back(type);
    message = community_messages().text("tui.model.watching_use_3_to_open_the_watchlist", {{"type_description_type", type_description(type)}});
}

void TuiModel::remove_selected_type() {
    if (packet_list_visible() || packet_view == TuiPacketView::Catalog) {
        return;
    }

    auto& types = packet_view == TuiPacketView::Hidden ? filter.excluded : watches;

    if (selected_type >= types.size()) {
        return;
    }

    types.erase(types.begin() + static_cast<std::ptrdiff_t>(selected_type));
    selected_type = types.empty() ? 0 : min(selected_type, types.size() - 1);
    detail_offset = 0;
    message = packet_view == TuiPacketView::Hidden ? community_messages().text("tui.model.type_restored_to_live_subject_to_its_other_filters") : community_messages().text("tui.model.type_removed_from_watchlist");
}

void TuiModel::clear_packet_types() {
    if (packet_list_visible() || packet_view == TuiPacketView::Catalog) {
        return;
    }

    auto& types = packet_view == TuiPacketView::Hidden ? filter.excluded : watches;
    types.clear();
    selected_type = 0;
    detail_offset = 0;
    message = packet_view == TuiPacketView::Hidden ? community_messages().text("tui.model.all_hidden_types_restored_to_live") : community_messages().text("tui.model.watchlist_cleared");
}

void TuiModel::open_watched_type() {
    if (packet_view != TuiPacketView::Watchlist || watch_traffic || selected_type >= watches.size()) {
        return;
    }

    watch_traffic = true;
    reset_view();
    message.clear();
}

void TuiModel::hide_selected_type() {
    if (!packet_list_visible() || !session || history.entries.empty()) {
        message = community_messages().text("tui.model.select_a_packet_to_hide_its_type");
        return;
    }

    const auto& entry = history.entries[selected];
    if (entry.context.state != ProtocolState::Play) {
        message = community_messages().text("tui.model.play_type_required");
        return;
    }

    const PacketHistoryExclusion item{entry.context.direction, entry.packet.identifier};

    if (std::find(filter.excluded.begin(), filter.excluded.end(), item) == filter.excluded.end()) {
        if (filter.excluded.size() == MAXIMUM_PACKET_TYPES) {
            message = community_messages().text("tui.model.exclusion_limit_reached_press_x_to_edit_the_list");
            return;
        }

        filter.excluded.push_back(item);
    }

    message = community_messages().text("tui.model.type_hidden_from_live_use_2_to_manage_hidden");

    if (!watch_traffic && !bookmarks_only) {
        reset_view();
    }
}

void TuiModel::clear_filters() {
    filter = {};
    reset_view();
    message = community_messages().text("tui.model.all_packet_filters_cleared");
}

bool TuiModel::is_bookmarked(std::uint64_t sequence) const {
    return session && bookmarks.contains({*session, sequence});
}

void TuiModel::toggle_bookmark() {
    if (!packet_list_visible() || !session || history.entries.empty()) {
        message = community_messages().text("tui.model.select_a_retained_packet_first");
        return;
    }

    const auto& entry = history.entries[selected];
    const BookmarkKey key{*session, entry.sequence};
    const auto found = bookmarks.find(key);

    if (found != bookmarks.end()) {
        bookmark_bytes -= found->second.packet.payload.size();
        bookmarks.erase(found);
        message = community_messages().text("tui.model.packet_unpinned");
    } else {
        if (bookmarks.size() >= MAXIMUM_BOOKMARKS || entry.packet.payload.size() > MAXIMUM_BOOKMARK_PAYLOAD_BYTES - bookmark_bytes) {
            message = community_messages().text("tui.model.pin_limit_reached_32_packets_1_mib_total_unpin");
            return;
        }

        bookmarks.emplace(key, entry);
        bookmark_bytes += entry.packet.payload.size();
        message = community_messages().text("tui.model.packet_pinned_in_memory_it_expires_when_this_session");
    }

    paused = true;

    if (bookmarks_only) {
        refresh_bookmarks();
    }
}

void TuiModel::toggle_bookmarks() {
    if (!packet_list_visible()) {
        return;
    }

    if (packet_view != TuiPacketView::Live) {
        select_packet_view(TuiPacketView::Live);
    }

    bookmarks_only = !bookmarks_only;
    reset_view();

    if (bookmarks_only) {
        refresh_bookmarks();
    }
}

void TuiModel::refresh_bookmarks() {
    const auto sequence = history.entries.empty() ? std::optional<std::uint64_t>{} : history.entries[selected].sequence;
    history = {};
    const auto applied_filter = display_filter();

    for (auto item = bookmarks.rbegin(); item != bookmarks.rend(); ++item) {
        if (item->first.session != session) {
            continue;
        }

        ++history.retained;
        history.retained_bytes += item->second.packet.payload.size();

        if (matches_history_filter(item->second, applied_filter)) {
            history.entries.push_back(item->second);
        }
    }

    selected = 0;

    if (sequence) {
        const auto found = find_if(history.entries.begin(), history.entries.end(), [sequence](const auto& entry) {
            return entry.sequence == *sequence;
        });

        if (found != history.entries.end()) {
            selected = static_cast<size_t>(found - history.entries.begin());
        }
    }
}

}
