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
using std::nullopt;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

string state_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake: return "Handshake";
        case ProtocolState::Status: return "Status";
        case ProtocolState::Login: return "Login";
        case ProtocolState::Configuration: return "Configuration";
        case ProtocolState::Play: return "Play";
    }
    return "Unknown";
}

string identifier_text(int32_t identifier) {
    ostringstream text;
    text << "0x" << std::hex << identifier;
    return text.str();
}

vector<string> wrapped(string_view text, size_t width) {
    vector<string> lines;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto count = min(width, newline == string_view::npos ? text.size() : newline);
        lines.emplace_back(text.substr(0, count));
        text.remove_prefix(count);
        if (!text.empty() && text.front() == '\n') text.remove_prefix(1);
    }
    return lines;
}

}

string terminal_text(string_view text, size_t maximum) {
    string result;
    result.reserve(min(text.size(), maximum));
    for (const unsigned char character : text) {
        if (result.size() == maximum) break;
        result.push_back(character >= 32 && character <= 126 ? static_cast<char>(character) : '?');
    }
    return result;
}

void TuiModel::reset_view() {
    history = {};
    selected = 0;
    detail_offset = 0;
    paused = false;
}

void TuiModel::refresh(vector<SessionSnapshot> active_sessions, const HistorySnapshotReader& read_history) {
    sessions = move(active_sessions);
    std::erase_if(bookmarks, [this](const auto& item) {
        const bool closed = find_if(sessions.begin(), sessions.end(), [&item](const auto& active) { return active.number == item.first.first; }) == sessions.end();
        if (closed) bookmark_bytes -= item.second.packet.payload.size();
        return closed;
    });
    if (!session || find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return item.number == *session; }) == sessions.end()) {
        const bool closed = session.has_value();
        session = sessions.empty() ? nullopt : std::optional(sessions.back().number);
        reset_view();
        if (closed) message = "Previous session closed; its displayed packets were released.";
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
    if (sessions.empty()) return;
    const auto current = find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return session && item.number == *session; });
    const auto index = current == sessions.end() ? 0 : (static_cast<size_t>(current - sessions.begin()) + 1) % sessions.size();
    session = sessions[index].number;
    reset_view();
    message.clear();
}

void TuiModel::move_selection(int offset) {
    paused = true;
    detail_offset = 0;
    if (history.entries.empty()) return;
    const auto next = static_cast<long long>(selected) + offset;
    selected = static_cast<size_t>(std::clamp(next, 0LL, static_cast<long long>(history.entries.size() - 1)));
}

void TuiModel::scroll_detail(int offset) {
    paused = true;
    detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, 4096LL));
}

void TuiModel::toggle_pause() {
    if (bookmarks_only) return;
    paused = !paused;
    if (!paused) selected = 0;
}

void TuiModel::cycle_direction() {
    if (!filter.direction) filter.direction = PacketDirection::ClientToServer;
    else if (*filter.direction == PacketDirection::ClientToServer) filter.direction = PacketDirection::ServerToClient;
    else filter.direction.reset();
    reset_view();
}

bool TuiModel::set_packet_filter(string_view text) {
    if (text.empty() || text == "all") {
        filter.identifier.reset();
    } else {
        const bool hexadecimal = text.starts_with("0x") || text.starts_with("0X");
        if (hexadecimal) text.remove_prefix(2);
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
    if (text.size() > 64 || terminal_text(text, text.size()) != text) {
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
        size_t low = 0, high = 0;
        const auto parse = [](string_view value, size_t& number) {
            const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
            return !value.empty() && result.ec == std::errc{} && result.ptr == value.data() + value.size() && number <= 65536;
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
    if (!filter.injected) filter.injected = false;
    else if (!*filter.injected) filter.injected = true;
    else filter.injected.reset();
    reset_view();
}

string TuiModel::exclusions_text() const {
    string text;
    for (const auto& excluded : filter.excluded) {
        if (!text.empty()) text += ',';
        if (excluded.direction) text += *excluded.direction == PacketDirection::ClientToServer ? "c2s:" : "s2c:";
        text += identifier_text(excluded.identifier);
    }
    return text;
}

bool TuiModel::set_exclusions(string_view text) {
    const string error = "Use up to 32 IDs: s2c:0x26,c2s:0x1b. Bare IDs hide both directions.";
    if (text.size() > 1024) { message = error; return false; }
    vector<PacketHistoryExclusion> excluded;
    if (!text.empty() && text != "all") {
        while (true) {
            const auto comma = text.find(',');
            auto token = text.substr(0, comma);
            while (token.starts_with(' ')) token.remove_prefix(1);
            while (token.ends_with(' ')) token.remove_suffix(1);
            PacketHistoryExclusion item{{}, 0};
            if (token.starts_with("c2s:")) { item.direction = PacketDirection::ClientToServer; token.remove_prefix(4); }
            else if (token.starts_with("s2c:")) { item.direction = PacketDirection::ServerToClient; token.remove_prefix(4); }
            const bool hexadecimal = token.starts_with("0x") || token.starts_with("0X");
            if (hexadecimal) token.remove_prefix(2);
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), item.identifier, hexadecimal ? 16 : 10);
            if (token.empty() || parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || item.identifier < 0) { message = error; return false; }
            if (std::find(excluded.begin(), excluded.end(), item) == excluded.end()) excluded.push_back(item);
            if (excluded.size() > 32) { message = error; return false; }
            if (comma == string_view::npos) break;
            text.remove_prefix(comma + 1);
        }
    }
    filter.excluded = move(excluded);
    reset_view();
    message = "Exclusions updated. Forwarding and file capture are unchanged.";
    return true;
}

void TuiModel::hide_selected_type() {
    if (!session || history.entries.empty()) { message = "Select a packet to hide its type."; return; }
    const auto& entry = history.entries[selected];
    const PacketHistoryExclusion item{entry.context.direction, entry.packet.identifier};
    if (std::find(filter.excluded.begin(), filter.excluded.end(), item) == filter.excluded.end()) {
        if (filter.excluded.size() == 32) { message = "Exclusion limit reached. Press x to edit the list."; return; }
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
    const auto key = std::pair(*session, entry.sequence);
    const auto found = bookmarks.find(key);
    if (found != bookmarks.end()) {
        bookmark_bytes -= found->second.packet.payload.size();
        bookmarks.erase(found);
        message = "Bookmark removed.";
    } else {
        if (bookmarks.size() >= 32 || entry.packet.payload.size() > 1024 * 1024 - bookmark_bytes) {
            message = "Bookmark limit reached (32 packets / 1 MiB total); remove one first.";
            return;
        }
        bookmarks.emplace(key, entry);
        bookmark_bytes += entry.packet.payload.size();
        message = "Bookmarked. Retained until removed or this session closes.";
    }
    paused = true;
    if (bookmarks_only) refresh_bookmarks();
}

void TuiModel::toggle_bookmarks() {
    bookmarks_only = !bookmarks_only;
    reset_view();
    if (bookmarks_only) refresh_bookmarks();
}

void TuiModel::refresh_bookmarks() {
    const auto sequence = history.entries.empty() ? std::optional<std::uint64_t>{} : history.entries[selected].sequence;
    history = {};
    for (auto item = bookmarks.rbegin(); item != bookmarks.rend(); ++item) {
        if (item->first.first != session) continue;
        ++history.retained;
        history.retained_bytes += item->second.packet.payload.size();
        if (matches_history_filter(item->second, filter)) history.entries.push_back(item->second);
    }
    selected = 0;
    if (sequence) {
        const auto found = find_if(history.entries.begin(), history.entries.end(), [sequence](const auto& entry) { return entry.sequence == *sequence; });
        if (found != history.entries.end()) selected = static_cast<size_t>(found - history.entries.begin());
    }
}

vector<string> TuiModel::status_lines() const {
    vector<string> lines;
    const auto current = find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return session && item.number == *session; });
    if (current != sessions.end()) {
        lines.push_back("Session " + to_string(current->number) + ": " + state_name(current->state) + ", protocol " + (current->protocol ? to_string(*current->protocol) : "unknown"));
        lines.push_back("AES: " + string(current->encrypted ? "enabled" : "disabled") + " | inspection: " + (current->inspecting ? "enabled" : "disabled") + " | injection: " + (current->ready ? "ready" : "not ready"));
        lines.push_back("Compression threshold: " + (current->compression_threshold ? to_string(*current->compression_threshold) + " bytes" : "disabled"));
        lines.push_back("Session byte counters: c2s=" + to_string(current->client_bytes) + " s2c=" + to_string(current->server_bytes));
    } else lines.push_back("No active session selected.");
    lines.push_back("Packet filters (AND):");
    lines.push_back("Direction: " + string(!filter.direction ? "both" : *filter.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID: " + (filter.identifier ? identifier_text(*filter.identifier) : "all"));
    lines.push_back("Name contains (case-insensitive): " + (filter.name.empty() ? string("any") : filter.name));
    lines.push_back("Origin: " + string(!filter.injected ? "any" : *filter.injected ? "injected" : "received") + " | payload bytes: " + (filter.minimum_bytes || filter.maximum_bytes ? to_string(filter.minimum_bytes.value_or(0)) + ":" + to_string(filter.maximum_bytes.value_or(65536)) : "any"));
    lines.push_back("Excluded packet types: " + (filter.excluded.empty() ? string("none") : exclusions_text()));
    lines.push_back("Bookmarks: " + to_string(bookmarks.size()) + "/32, " + to_string(bookmark_bytes) + "/1048576 bytes across active sessions.");
    lines.push_back("Bookmarks are local and expire when their session closes.");
    return lines;
}

vector<string> TuiModel::render(size_t columns, size_t rows, const vector<string>& logs) const {
    if (columns < 80 || rows < 24) return {"m1tmc: terminal must be at least 80 columns x 24 rows.", "Resize the terminal, or press q to quit."};
    const size_t width = min(columns - 1, size_t{199});
    rows = min(rows, size_t{70});
    vector<string> lines;
    lines.push_back("m1tmc | M12.4 packet inspector | " + string(bookmarks_only ? "BOOKMARKS" : paused ? "PAUSED VIEW (traffic continues)" : "LIVE"));
    string summary = "No active sessions. Join Minecraft through the proxy.";
    const auto current = find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return session && item.number == *session; });
    if (current != sessions.end()) {
        summary = "Session " + to_string(current->number) + " / " + to_string(sessions.size()) + " active | " + state_name(current->state) + " | protocol " + (current->protocol ? to_string(*current->protocol) : "unknown") + " | AES " + (current->encrypted ? "on" : "off") + " | " + (current->ready ? "ready" : "not ready");
    }
    lines.push_back(summary);
    lines.push_back("Filters: " + string(!filter.direction ? "both" : *filter.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " id=" + (filter.identifier ? identifier_text(*filter.identifier) : "all") + " name=" + (filter.name.empty() ? "any" : filter.name) + " origin=" + (!filter.injected ? "any" : *filter.injected ? "injected" : "received") + " hidden=" + to_string(filter.excluded.size()) + " [i: details]");
    lines.push_back(string(bookmarks_only ? "Bookmarks: " : "History: ") + to_string(history.retained) + " packets / " + to_string(history.retained_bytes) + " bytes | evicted " + to_string(history.evicted) + " | skipped " + to_string(history.skipped));
    const size_t left_width = width / 2;
    const size_t right_width = width - left_width - 3;
    const size_t body_rows = rows - 11;
    vector<string> detail;
    if (!history.entries.empty()) {
        const auto& entry = history.entries[selected];
        detail.push_back("Sequence " + to_string(entry.sequence) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"));
        detail.push_back("Protocol " + to_string(entry.context.protocol_version) + " | ID " + identifier_text(entry.packet.identifier));
        detail.push_back("Original payload: " + to_string(entry.packet.payload.size()) + " bytes");
        const auto fields = wrapped(describe_packet(entry.packet, entry.context), right_width);
        detail.insert(detail.end(), fields.begin(), fields.end());
    } else {
        detail.push_back("No retained packets match.");
        detail.push_back("Play packets appear after login.");
    }
    auto pane = [left_width, right_width](string_view left, string_view right) {
        auto first = terminal_text(left, left_width);
        first.resize(left_width, ' ');
        return first + " | " + terminal_text(right, right_width);
    };
    lines.push_back(pane(bookmarks_only ? "BOOKMARKS (newest first)" : "PACKETS (newest first)", "INSPECT ORIGINAL ([ ] scroll)"));
    const size_t detail_first = min(detail_offset, detail.size() > body_rows ? detail.size() - body_rows : 0);
    const size_t first = selected >= body_rows ? selected - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        string left;
        const size_t index = first + row;
        if (index < history.entries.size()) {
            const auto& entry = history.entries[index];
            left = string(index == selected ? "> " : "  ") + to_string(entry.sequence) + (is_bookmarked(entry.sequence) ? " B " : " ") + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + identifier_text(entry.packet.identifier) + " " + to_string(entry.packet.payload.size()) + "B " + (entry.injected ? "* " : "") + packet_name(entry.packet, entry.context);
        }
        lines.push_back(pane(left, detail_first + row < detail.size() ? detail[detail_first + row] : ""));
    }
    lines.push_back("LOG (recent lines; * marks injected packets)");
    for (size_t index = 0; index < 3; ++index) {
        const size_t first_log = logs.size() > 3 ? logs.size() - 3 : 0;
        lines.push_back(first_log + index < logs.size() ? logs[first_log + index] : "");
    }
    lines.push_back(message);
    lines.push_back("F fingerprint | E entities | S scripts | t intercept | u bytes | n draft | v drafts | / search | h hide | x exclusions | Esc back | ? help | q quit");
    for (auto& line : lines) line = terminal_text(line, width);
    return lines;
}

}
