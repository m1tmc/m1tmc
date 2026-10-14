#include "ui/TuiModel.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::find_if;
using std::int32_t;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_SIZE_FILTER_BYTES = 64 * 1024;
constexpr long long MAXIMUM_PACKET_DETAIL_LINES = 4096;
constexpr size_t MAXIMUM_NAME_FILTER_CHARACTERS = 64;
constexpr size_t MAXIMUM_EXCLUSION_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_EXCLUDED_PACKET_TYPES = 32;
constexpr size_t MAXIMUM_BOOKMARKS = 32;
constexpr size_t MAXIMUM_BOOKMARK_PAYLOAD_BYTES = 1024 * 1024;

string state_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake:
            return "Handshake";
        case ProtocolState::Status:
            return "Status";
        case ProtocolState::Login:
            return "Login";
        case ProtocolState::Configuration:
            return "Configuration";
        case ProtocolState::Play:
            return "Play";
    }
    return "Unknown";
}

string identifier_text(int32_t identifier) {
    ostringstream text;
    text << "0x" << std::hex << identifier;
    return text.str();
}

string_view filter_direction(const PacketHistoryFilter& filter) {
    if (!filter.direction) {
        return "both";
    }
    return *filter.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
}

string_view filter_origin(const PacketHistoryFilter& filter) {
    if (!filter.injected) {
        return "any";
    }
    return *filter.injected ? "injected" : "received";
}

string filter_size(const PacketHistoryFilter& filter) {
    if (!filter.minimum_bytes && !filter.maximum_bytes) {
        return "any";
    }
    return to_string(filter.minimum_bytes.value_or(0)) + ":" + to_string(filter.maximum_bytes.value_or(MAXIMUM_SIZE_FILTER_BYTES));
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

void TuiModel::refresh(vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history) {
    sessions = move(active_sessions);
    for (auto bookmark = bookmarks.begin(); bookmark != bookmarks.end();) {
        if (find_session(bookmark->first.session)) {
            ++bookmark;
            continue;
        }
        bookmark_bytes -= bookmark->second.packet.payload.size();
        bookmark = bookmarks.erase(bookmark);
    }
    if (!session || !find_session(*session)) {
        const bool closed = session.has_value();
        session.reset();
        if (!sessions.empty()) {
            session = sessions.back().number;
        }
        reset_view();
        if (closed) {
            message = "Previous session closed; its displayed packets were released.";
        }
    }
    if (bookmarks_only) {
        refresh_bookmarks();
    } else if (session && !paused) {
        history = read_history(*session, filter);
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
    if (bookmarks_only) {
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
        if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || identifier < 0) {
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
        message = "Name filter must contain at most 64 printable ASCII characters.";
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
            return !value.empty() && result.ec == std::errc{} && result.ptr == value.data() + value.size() && number <= MAXIMUM_SIZE_FILTER_BYTES;
        };
        if (separator == string_view::npos || !parse(text.substr(0, separator), low) || !parse(text.substr(separator + 1), high) || low > high) {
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

string TuiModel::exclusions_text() const {
    string text;
    for (const auto& excluded : filter.excluded) {
        if (!text.empty()) {
            text += ',';
        }
        if (excluded.direction) {
            text += *excluded.direction == PacketDirection::ClientToServer ? "c2s:" : "s2c:";
        }
        text += identifier_text(excluded.identifier);
    }
    return text;
}

bool TuiModel::set_exclusions(string_view text) {
    const string error = "Use up to 32 IDs: s2c:0x26,c2s:0x1b. Bare IDs hide both directions.";
    if (text.size() > MAXIMUM_EXCLUSION_FILTER_CHARACTERS) {
        message = error;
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
            if (token.empty() || parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || item.identifier < 0) {
                message = error;
                return false;
            }
            if (std::find(excluded.begin(), excluded.end(), item) == excluded.end()) {
                excluded.push_back(item);
            }
            if (excluded.size() > MAXIMUM_EXCLUDED_PACKET_TYPES) {
                message = error;
                return false;
            }
            if (comma == string_view::npos) {
                break;
            }
            text.remove_prefix(comma + 1);
        }
    }
    filter.excluded = move(excluded);
    reset_view();
    message = "Exclusions updated. Forwarding and file capture are unchanged.";
    return true;
}

void TuiModel::hide_selected_type() {
    if (!session || history.entries.empty()) {
        message = "Select a packet to hide its type.";
        return;
    }
    const auto& entry = history.entries[selected];
    const PacketHistoryExclusion item{entry.context.direction, entry.packet.identifier};
    if (std::find(filter.excluded.begin(), filter.excluded.end(), item) == filter.excluded.end()) {
        if (filter.excluded.size() == MAXIMUM_EXCLUDED_PACKET_TYPES) {
            message = "Exclusion limit reached. Press x to edit the list.";
            return;
        }
        filter.excluded.push_back(item);
    }
    message = "Hidden " + string(entry.context.direction == PacketDirection::ClientToServer ? "c2s:" : "s2c:") + identifier_text(entry.packet.identifier) + ". Press x to edit exclusions or a to clear filters.";
    reset_view();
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
    if (!session || history.entries.empty()) {
        message = "Select a retained packet first.";
        return;
    }
    const auto& entry = history.entries[selected];
    const BookmarkKey key{*session, entry.sequence};
    const auto found = bookmarks.find(key);
    if (found != bookmarks.end()) {
        bookmark_bytes -= found->second.packet.payload.size();
        bookmarks.erase(found);
        message = "Bookmark removed.";
    } else {
        if (bookmarks.size() >= MAXIMUM_BOOKMARKS || entry.packet.payload.size() > MAXIMUM_BOOKMARK_PAYLOAD_BYTES - bookmark_bytes) {
            message = "Bookmark limit reached (32 packets / 1 MiB total); remove one first.";
            return;
        }
        bookmarks.emplace(key, entry);
        bookmark_bytes += entry.packet.payload.size();
        message = "Bookmarked. Retained until removed or this session closes.";
    }
    paused = true;
    if (bookmarks_only) {
        refresh_bookmarks();
    }
}

void TuiModel::toggle_bookmarks() {
    bookmarks_only = !bookmarks_only;
    reset_view();
    if (bookmarks_only) {
        refresh_bookmarks();
    }
}

void TuiModel::refresh_bookmarks() {
    const auto sequence = history.entries.empty() ? std::optional<std::uint64_t>{} : history.entries[selected].sequence;
    history = {};
    for (auto item = bookmarks.rbegin(); item != bookmarks.rend(); ++item) {
        if (item->first.session != session) {
            continue;
        }
        ++history.retained;
        history.retained_bytes += item->second.packet.payload.size();
        if (matches_history_filter(item->second, filter)) {
            history.entries.push_back(item->second);
        }
    }
    selected = 0;
    if (sequence) {
        const auto found = find_if(history.entries.begin(), history.entries.end(), [sequence](const auto& entry) { return entry.sequence == *sequence; });
        if (found != history.entries.end()) {
            selected = static_cast<size_t>(found - history.entries.begin());
        }
    }
}

vector<string> TuiModel::status_lines() const {
    vector<string> lines;
    const SessionSnapshot* current = session ? find_session(*session) : nullptr;
    if (current) {
        lines.push_back("Session " + to_string(current->number) + ": " + state_name(current->state) + ", protocol " + (current->protocol ? to_string(*current->protocol) : "unknown"));
        lines.push_back("AES: " + string(current->encrypted ? "enabled" : "disabled") + " | inspection: " + (current->inspecting ? "enabled" : "disabled") + " | injection: " + (current->ready ? "ready" : "not ready"));
        lines.push_back("Compression threshold: " + (current->compression_threshold ? to_string(*current->compression_threshold) + " bytes" : "disabled"));
        lines.push_back("Session byte counters: c2s=" + to_string(current->client_bytes) + " s2c=" + to_string(current->server_bytes));
    } else {
        lines.push_back("No active session selected.");
    }
    lines.push_back("History: " + to_string(history.retained) + " packets / " + to_string(history.retained_bytes) + "B, " + to_string(history.evicted) + " evicted, " + to_string(history.skipped) + " skipped.");
    lines.push_back("Packet filters (AND):");
    lines.push_back("Direction: " + string(filter_direction(filter)) + " | ID: " + (filter.identifier ? identifier_text(*filter.identifier) : "all"));
    lines.push_back("Name contains (case-insensitive): " + (filter.name.empty() ? string("any") : filter.name));
    lines.push_back("Origin: " + string(filter_origin(filter)) + " | payload bytes: " + filter_size(filter));
    lines.push_back("Excluded packet types: " + (filter.excluded.empty() ? string("none") : exclusions_text()));
    lines.push_back("Bookmarks: " + to_string(bookmarks.size()) + "/32, " + to_string(bookmark_bytes) + "/1048576 bytes across active sessions.");
    lines.push_back("Bookmarks are local and expire when their session closes.");
    return lines;
}

string TuiModel::packet_row(const PacketHistoryEntry& entry, bool current) const {
    string row = current ? "> " : "  ";
    row += to_string(entry.sequence);
    row += is_bookmarked(entry.sequence) ? " B " : " ";
    row += entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    row += " " + identifier_text(entry.packet.identifier);
    row += " " + to_string(entry.packet.payload.size()) + "B ";
    if (entry.injected) {
        row += "* ";
    }
    row += packet_name(entry.packet, entry.context);
    return row;
}

vector<string> TuiModel::packet_details(size_t width) const {
    if (history.entries.empty()) {
        return {"No matching packets.", "a clears filters; Play starts after login."};
    }
    const auto& entry = history.entries[selected];
    vector<string> detail;
    detail.push_back("#" + to_string(entry.sequence) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | " + identifier_text(entry.packet.identifier));
    detail.push_back(to_string(entry.packet.payload.size()) + "B original payload");
    const auto fields = wrap_terminal_lines(describe_packet(entry.packet, entry.context), width);
    detail.insert(detail.end(), fields.begin(), fields.end());
    return detail;
}

TuiPage TuiModel::render(size_t columns, size_t rows) const {
    TuiPage page;
    string view_state = "live";
    if (bookmarks_only) {
        view_state = "saved snapshots";
    } else if (paused) {
        view_state = "paused view; traffic continues";
    }
    page.title = string(bookmarks_only ? "Bookmarks" : "Packets") + " | " + view_state + " | " + to_string(history.retained) + " retained";
    const SessionSnapshot* current = nullptr;
    if (session) {
        current = find_session(*session);
    }
    if (current) {
        page.status.push_back("Session " + to_string(current->number) + " | " + state_name(current->state) + " | protocol " + (current->protocol ? to_string(*current->protocol) : "unknown") + " | AES " + (current->encrypted ? "on" : "off") + " | " + (current->ready ? "ready" : "not ready"));
    } else {
        page.status.push_back("No active session. Join Minecraft through the proxy.");
    }
    page.status.push_back("Filter: " + string(filter_direction(filter)) + " | ID " + (filter.identifier ? identifier_text(*filter.identifier) : "all") + " | name " + (filter.name.empty() ? "any" : filter.name));
    page.status.push_back("Origin " + string(filter_origin(filter)) + " | size " + filter_size(filter) + " | hidden " + to_string(filter.excluded.size()) + " | evicted " + to_string(history.evicted) + " | skipped " + to_string(history.skipped));
    page.primary.title = bookmarks_only ? "BOOKMARKS" : "PACKETS";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    for (size_t index = 0; index < history.entries.size(); ++index) {
        page.primary.lines.push_back(packet_row(history.entries[index], index == selected));
    }
    page.secondary.title = "ORIGINAL | [ ] scroll";
    const size_t detail_columns = std::max(size_t{1}, columns / 2 - 2);
    page.secondary.lines = packet_details(detail_columns);
    page.secondary.offset = detail_offset;
    page.message = message;
    page.shortcuts = {"Space live/pause | / name | f ID | d direction | h hide | b bookmark", "Tab session | [ ] details | a clear filters"};
    page.actions = {{"Space Pause", ' '}, {"n Draft", 'n'}, {"u Bytes", 'u'}, {"/ Filter", '/'}, {"f ID", 'f'}, {"b Bookmark", 'b'}, {"B Bookmarks", 'B'}};
    if (history.entries.empty()) {
        for (auto& action : page.actions) {
            if (action.key == 'n' || action.key == 'u' || action.key == 'b') {
                action.enabled = false;
            }
        }
    }
    if (paused) {
        page.actions.front().label = "Space Live";
    }
    static_cast<void>(rows);
    return page;
}

}
