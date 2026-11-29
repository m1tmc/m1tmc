// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiModel.hpp"

#include <algorithm>
#include <charconv>
#include <utility>

namespace m1tmc {

using std::find_if;
using std::int32_t;
using std::min;
using std::move;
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

    types = move(excluded);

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

void TuiModel::refresh(vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history, std::optional<int32_t> protocol) {
    sessions = move(active_sessions);

    for (auto bookmark = bookmarks.begin(); bookmark != bookmarks.end();) {
        if (find_session(bookmark->first.session)) {
            ++bookmark;
            continue;
        }

        bookmark_bytes -= bookmark->second.packet.payload.size();
        bookmark = bookmarks.erase(bookmark);
    }

    const auto compatible = [&](const auto& item) {
        return item.ready &&
            item.encrypted &&
            item.state == ProtocolState::Play &&
            (!protocol || item.protocol == protocol);
    };
    const auto* current = session ? find_session(*session) : nullptr;

    if (!current || (protocol && !compatible(*current))) {
        const bool closed = session && !current;
        session.reset();
        const auto ready = std::count_if(sessions.begin(), sessions.end(), compatible);

        if (ready == 1) {
            session = std::find_if(sessions.begin(), sessions.end(), compatible)->number;
        } else if (!protocol && sessions.size() == 1) {
            session = sessions.front().number;
        }

        reset_view();

        if (closed) {
            message = "Previous connection closed; its displayed packets were released.";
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
            message = "Invalid packet ID. Use decimal, 0x-prefixed hex, or all.";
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
        message = "Name filter must contain printable UTF-8 text within 64 bytes.";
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
            message = "Size filter: min:max bytes, 0 <= min <= max <= 65536, or blank.";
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
        message = "Use up to 32 IDs: s2c:0x26,c2s:0x1b. Bare IDs hide both directions.";
        return false;
    }

    if (packet_view == TuiPacketView::Hidden) {
        selected_type = 0;
    }

    reset_view();
    message = "Hidden types updated. Forwarding and file capture are unchanged.";

    return true;
}

bool TuiModel::set_watches(string_view text) {
    if (!parse_packet_types(text, watches)) {
        message = "Use up to 32 IDs: s2c:0x26,c2s:0x1b. Bare IDs watch both directions.";
        return false;
    }

    selected_type = 0;
    watch_traffic = false;
    reset_view();
    message = "Watchlist updated.";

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
        message = "Select a packet to watch its type, or use W to edit the watchlist.";
        return;
    }

    const auto& entry = history.entries[selected];
    const PacketHistoryExclusion type{entry.context.direction, entry.packet.identifier};

    if (std::find(watches.begin(), watches.end(), type) != watches.end()) {
        message = "This packet type is already watched. Use 3 to open the Watchlist.";
        return;
    }

    if (watches.size() >= MAXIMUM_PACKET_TYPES) {
        message = "Watchlist limit reached (32 types). Remove a type first.";
        return;
    }

    watches.push_back(type);
    message = "Watching " + type_description(type) + ". Use 3 to open the Watchlist.";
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
    message = packet_view == TuiPacketView::Hidden ? "Type restored to Live, subject to its other filters." : "Type removed from Watchlist.";
}

void TuiModel::clear_packet_types() {
    if (packet_list_visible() || packet_view == TuiPacketView::Catalog) {
        return;
    }

    auto& types = packet_view == TuiPacketView::Hidden ? filter.excluded : watches;
    types.clear();
    selected_type = 0;
    detail_offset = 0;
    message = packet_view == TuiPacketView::Hidden ? "All hidden types restored to Live." : "Watchlist cleared.";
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
        message = "Select a packet to hide its type.";
        return;
    }

    const auto& entry = history.entries[selected];
    const PacketHistoryExclusion item{entry.context.direction, entry.packet.identifier};

    if (std::find(filter.excluded.begin(), filter.excluded.end(), item) == filter.excluded.end()) {
        if (filter.excluded.size() == MAXIMUM_PACKET_TYPES) {
            message = "Exclusion limit reached. Press x to edit the list.";
            return;
        }

        filter.excluded.push_back(item);
    }

    message = "Type hidden from Live. Use 2 to manage hidden types; watched traffic stays visible.";

    if (!watch_traffic && !bookmarks_only) {
        reset_view();
    }
}

void TuiModel::clear_filters() {
    filter = {};
    reset_view();
    message = "All packet filters cleared.";
}

bool TuiModel::is_bookmarked(std::uint64_t sequence) const {
    return session && bookmarks.contains({*session, sequence});
}

void TuiModel::toggle_bookmark() {
    if (!packet_list_visible() || !session || history.entries.empty()) {
        message = "Select a retained packet first.";
        return;
    }

    const auto& entry = history.entries[selected];
    const BookmarkKey key{*session, entry.sequence};
    const auto found = bookmarks.find(key);

    if (found != bookmarks.end()) {
        bookmark_bytes -= found->second.packet.payload.size();
        bookmarks.erase(found);
        message = "Packet unpinned.";
    } else {
        if (bookmarks.size() >= MAXIMUM_BOOKMARKS || entry.packet.payload.size() > MAXIMUM_BOOKMARK_PAYLOAD_BYTES - bookmark_bytes) {
            message = "Pin limit reached (32 packets / 1 MiB total); unpin a packet first.";
            return;
        }

        bookmarks.emplace(key, entry);
        bookmark_bytes += entry.packet.payload.size();
        message = "Packet pinned in memory. It expires when this session closes.";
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
