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
    if (!session || find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return item.number == *session; }) == sessions.end()) {
        const bool closed = session.has_value();
        session = sessions.empty() ? nullopt : std::optional(sessions.back().number);
        reset_view();
        if (closed) message = "Previous session closed; its displayed packets were released.";
    }
    if (session && !paused) {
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
    detail_offset = static_cast<size_t>(std::clamp(static_cast<long long>(detail_offset) + offset, 0LL, 32LL));
}

void TuiModel::toggle_pause() {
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

vector<string> TuiModel::render(size_t columns, size_t rows, const vector<string>& logs) const {
    if (columns < 80 || rows < 24) return {"m1tmc: terminal must be at least 80 columns x 24 rows.", "Resize the terminal, or press q to quit."};
    const size_t width = min(columns - 1, size_t{199});
    rows = min(rows, size_t{70});
    vector<string> lines;
    lines.push_back("m1tmc | M11.2 packet inspector | " + string(paused ? "PAUSED VIEW (traffic continues)" : "LIVE"));
    string summary = "No active sessions. Join Minecraft through the proxy.";
    const auto current = find_if(sessions.begin(), sessions.end(), [this](const auto& item) { return session && item.number == *session; });
    if (current != sessions.end()) {
        summary = "Session " + to_string(current->number) + " / " + to_string(sessions.size()) + " active | " + state_name(current->state) + " | protocol " + (current->protocol ? to_string(*current->protocol) : "unknown") + " | AES " + (current->encrypted ? "on" : "off") + " | " + (current->ready ? "ready" : "not ready");
    }
    lines.push_back(summary);
    lines.push_back("Direction: " + string(!filter.direction ? "both" : *filter.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID: " + (filter.identifier ? identifier_text(*filter.identifier) : "all") + " | shown " + to_string(history.entries.size()) + " (max 100 / 1 MiB snapshot)");
    lines.push_back("History: " + to_string(history.retained) + " packets / " + to_string(history.retained_bytes) + " bytes | evicted " + to_string(history.evicted) + " | skipped " + to_string(history.skipped));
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
    lines.push_back(pane("PACKETS (newest first)", "INSPECT ORIGINAL ([ ] scroll)"));
    const size_t detail_first = min(detail_offset, detail.size() > body_rows ? detail.size() - body_rows : 0);
    const size_t first = selected >= body_rows ? selected - body_rows + 1 : 0;
    for (size_t row = 0; row < body_rows; ++row) {
        string left;
        const size_t index = first + row;
        if (index < history.entries.size()) {
            const auto& entry = history.entries[index];
            left = string(index == selected ? "> " : "  ") + to_string(entry.sequence) + " " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + identifier_text(entry.packet.identifier) + " " + to_string(entry.packet.payload.size()) + "B " + (entry.injected ? "* " : "") + packet_name(entry.packet, entry.context);
        }
        lines.push_back(pane(left, detail_first + row < detail.size() ? detail[detail_first + row] : ""));
    }
    lines.push_back("LOG (recent lines; * marks injected packets)");
    for (size_t index = 0; index < 3; ++index) {
        const size_t first_log = logs.size() > 3 ? logs.size() - 3 : 0;
        lines.push_back(first_log + index < logs.size() ? logs[first_log + index] : "");
    }
    lines.push_back(message);
    lines.push_back("n draft | v drafts | j/k select | Space pause | d dir | f ID | Tab session | q quit");
    for (auto& line : lines) line = terminal_text(line, width);
    return lines;
}

}
