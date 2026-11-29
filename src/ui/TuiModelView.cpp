// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiModel.hpp"

#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::int32_t;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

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
        return "both directions";
    }

    return *filter.direction == PacketDirection::ClientToServer ? "client to server" : "server to client";
}

string_view filter_origin(const PacketHistoryFilter& filter) {
    if (!filter.injected) {
        return "all traffic";
    }

    return *filter.injected ? "injected packets" : "received traffic";
}

string packet_types_text(const vector<PacketHistoryExclusion>& types) {
    string text;

    for (const auto& type : types) {
        if (!text.empty()) {
            text += ',';
        }

        if (type.direction) {
            text += *type.direction == PacketDirection::ClientToServer ? "c2s:" : "s2c:";
        }

        text += identifier_text(type.identifier);
    }

    return text;
}

}

string TuiModel::size_filter_text() const {
    if (!filter.minimum_bytes && !filter.maximum_bytes) {
        return "any";
    }

    return to_string(filter.minimum_bytes.value_or(0)) + ".." + to_string(filter.maximum_bytes.value_or(MAXIMUM_SIZE_FILTER_BYTES)) + " bytes";
}

string TuiModel::exclusions_text() const {
    return packet_types_text(filter.excluded);
}

string TuiModel::watches_text() const {
    return packet_types_text(watches);
}

vector<string> TuiModel::connection_status() const {
    vector<string> lines;
    const SessionSnapshot* current = session ? find_session(*session) : nullptr;

    if (current) {
        string sending = " | Forward only";

        if (current->ready) {
            sending = " | Sending: ready";
        } else if (current->inspecting) {
            sending = " | Sending: unavailable";
        }

        lines.push_back(current->phase_label() + sending);

        if (sessions.size() > 1) {
            lines.push_back("Connection " + to_string(static_cast<size_t>(current - sessions.data()) + 1) + " of " + to_string(sessions.size()) + " | Session #" + to_string(current->number) + " | Tab chooses another connection");
        }
    } else {
        lines.push_back( sessions.empty() ? "No active connection. Join Minecraft through the proxy." : "Choose a connection with Tab before using packet actions.");
    }

    return lines;
}

vector<string> TuiModel::operational_status() const {
    vector<string> lines{"Selected connection"};
    const auto* current = session ? find_session(*session) : nullptr;

    if (!current) {
        lines.push_back(sessions.empty() ? "No active Minecraft connection." : "Choose a connection with Tab to inspect its status.");
        return lines;
    }

    if (sessions.size() > 1) {
        lines.push_back("Connection " + to_string(static_cast<size_t>(current - sessions.data()) + 1) + " of " + to_string(sessions.size()) + " | Tab changes selection");
    }

    lines.push_back((current->inspecting ? string{} : "Last observed: ") + current->connection_label());
    lines.push_back(string("Encryption: ") + (current->encrypted || current->wire_encrypted ? "enabled" : "not enabled") +
                    (!current->inspecting && !current->wire_encrypted && !current->encrypted ? " at last observation" : ""));
    lines.push_back(string("Compression: ") + (current->compression_threshold ? "threshold " + to_string(*current->compression_threshold) + " bytes" : "not enabled") +
                    (current->inspecting ? "" : " (last observed)"));
    string inspection = "encrypted traffic; Play not ready";

    if (!current->inspecting) {
        inspection = "relay only; current phase unavailable";
    } else if (!current->encrypted) {
        inspection = "plaintext traffic";
    } else if (current->ready) {
        inspection = "encrypted Play ready";
    }

    lines.push_back("Inspection: " + inspection);
    lines.push_back(string("Packet sending: ") + (current->ready ? "available" : "unavailable"));
    lines.push_back("Socket bytes written this connection: c2s " + to_string(current->client_bytes) + " B | s2c " + to_string(current->server_bytes) + " B");
    lines.push_back("Outbound queue: " + to_string(current->delayed_writes) + " writes | " + to_string(current->delayed_write_bytes) + " B");

    if (current->c2s_delay_ms || current->s2c_delay_ms) {
        lines.push_back("Network delay: c2s " + to_string(current->c2s_delay_ms) + " ms | s2c " + to_string(current->s2c_delay_ms) + " ms");
    }

    return lines;
}

vector<string> TuiModel::status_lines() const {
    auto lines = operational_status();
    const SessionSnapshot* current = session ? find_session(*session) : nullptr;

    if (current) {
        lines.push_back("Session #" + to_string(current->number) + " | " + current->connection_label());
        lines.push_back("Protocol generation: " + to_string(current->protocol_generation));
        lines.push_back("Observation sequence: " + to_string(current->observation_sequence));
    }

    if (sessions.size() > 1) {
        lines.insert(lines.end(), {"", "Active Minecraft sessions"});

        for (size_t index = 0; index < sessions.size(); ++index) {
            const auto& connection = sessions[index];
            lines.push_back("Connection " + to_string(index + 1) + (connection.number == session ? " (selected): " : ": ") +
                            (connection.inspecting ? "" : "last observed ") + connection.connection_label());
        }
    }

    lines.insert(lines.end(), {"", "Packet retention and display"});

    if (packet_list_visible()) {
        lines.push_back("Displayed packet snapshot (retained; not live counters): " + to_string(history.retained) + " packets / " + to_string(history.retained_bytes) + "B, " + to_string(history.evicted) + " evicted, " + to_string(history.skipped) + " skipped.");
    } else {
        lines.push_back("History counters: open Live or watched traffic to load a packet snapshot.");
    }

    lines.push_back("Live display filters (AND):");
    lines.push_back("Direction: " + string(filter_direction(filter)) + " | ID: " + (filter.identifier ? identifier_text(*filter.identifier) : "all"));
    lines.push_back("Name contains (case-insensitive): " + (filter.name.empty() ? string("any") : filter.name));
    lines.push_back("Origin: " + string(filter_origin(filter)) + " | payload bytes: " + size_filter_text());
    lines.push_back("Hidden Play types (Live only): " + (filter.excluded.empty() ? string("none") : exclusions_text()));
    lines.push_back("Pinned packets: " + to_string(bookmarks.size()) + "/32, " + to_string(bookmark_bytes) + "/1048576 bytes across active connections.");
    lines.push_back("Pins are kept in memory and expire when their session closes.");
    lines.push_back("Watched Play types: " + (watches.empty() ? string("none") : watches_text()));
    lines.push_back("Hidden and watched type lists apply across sessions in this workbench; not saved to disk.");

    return lines;
}

string TuiModel::packet_row(const PacketHistoryEntry& entry, bool current, size_t sequence_width, size_t identifier_width, size_t size_width) const {
    ostringstream row;
    row << (current ? "> " : "  ") << std::setw(static_cast<int>(sequence_width)) << entry.sequence << ' '
        << (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << ' ' << std::left << std::setw(static_cast<int>(identifier_width)) << identifier_text(entry.packet.identifier) << ' ' << std::right << std::setw(static_cast<int>(size_width)) << entry.packet.payload.size() << "B " << packet_name(entry.packet, entry.context);

    if (is_bookmarked(entry.sequence)) {
        row << " [pin]";
    }

    if (entry.injected) {
        row << " *";
    }

    return row.str();
}

vector<string> TuiModel::packet_details() const {
    if (history.entries.empty()) {
        const auto* current = session ? find_session(*session) : nullptr;

        if (!current) {
            return sessions.empty() ? vector<string>{"No connection selected.", "Start on Home, then connect Minecraft to the join address."}
                                    : vector<string>{"Choose a connection with Tab.", "Packet actions use only the chosen connection."};
        }

        if (bookmarks_only) {
            return {
                "No pinned packets match this view.",
                "b pins a selected packet; B returns to all packets.",
                "Pins survive history eviction, but expire with their session.",
                "Ctrl+F reviews filters; a clears them."
            };
        }

        if (!current->inspecting) {
            return {
                "This session is relaying traffic without packet inspection.",
                "Choose an inspection mode in Settings, then restart the service and reconnect Minecraft."
            };
        }

        if (current->state != ProtocolState::Play) {
            return {
                "Waiting for Play packets.",
                "Current phase: " + state_name(current->state) + ".",
                "Packet history appears after login and configuration finish."
            };
        }

        if (watch_traffic) {
            return {
                "No retained packets match this watched type.",
                "Wait for matching traffic, or press Esc to choose another type.",
                "Watching does not recover evicted or skipped packets. Space resumes a paused view."
            };
        }

        if (!filter_summary().empty()) {
            return {
                "No packets match these display filters.",
                "Ctrl+F reviews the filters; a clears all filters.",
                "Filtering this view does not change traffic or file capture."
            };
        }

        return {
            paused ? "The view is paused with no retained packets." : "No Play packets retained yet.",
            "Space resumes the view; traffic continues while the view is paused.",
            "F8 shows history retention and file capture status."
        };
    }

    const auto& entry = history.entries[selected];
    vector<string> detail;
    detail.push_back("Name: " + packet_name(entry.packet, entry.context));
    detail.push_back("#" + to_string(entry.sequence) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | " + identifier_text(entry.packet.identifier));
    detail.push_back(to_string(entry.packet.payload.size()) + " bytes | " + (entry.injected ? "Injected packet" : "Received traffic") + " | to " +
                     (entry.context.direction == PacketDirection::ClientToServer ? "server" : "client"));
    const auto fields = wrap_terminal_lines(describe_packet(entry.packet, entry.context), 4096);

    for (const auto& line : fields) {
        if (!line.starts_with("Name: ") && !line.starts_with("Hex: ") && !line.starts_with("Ranges: ")) {
            detail.push_back(line);
        }
    }

    detail.push_back("Payload preview");
    constexpr size_t PREVIEW_BYTES = 32;

    for (size_t start = 0; start < min(entry.packet.payload.size(), PREVIEW_BYTES); start += 8) {
        ostringstream preview;
        preview << std::hex << std::setfill('0') << std::setw(8) << start << "  ";
        string ascii;

        for (size_t index = start; index < start + 8; ++index) {
            if (index == start + 4) {
                preview << ' ';
            }

            if (index < entry.packet.payload.size()) {
                const auto value = std::to_integer<unsigned int>(entry.packet.payload[index]);
                preview << std::setw(2) << value << ' ';
                ascii += value >= ' ' && value <= '~' ? static_cast<char>(value) : '.';
            } else {
                preview << "   ";
                ascii += ' ';
            }
        }

        preview << " |" << ascii << '|';
        detail.push_back(preview.str());
    }

    if (entry.packet.payload.size() > PREVIEW_BYTES) {
        detail.push_back("+" + to_string(entry.packet.payload.size() - PREVIEW_BYTES) + " bytes | u opens the complete payload");
    }

    return detail;
}

string TuiModel::filter_summary() const {
    vector<string> parts;

    if (filter.identifier) {
        parts.push_back("ID " + identifier_text(*filter.identifier));
    }

    if (!filter.name.empty()) {
        parts.push_back("name \"" + filter.name + '"');
    }

    if (filter.direction) {
        parts.emplace_back(filter_direction(filter));
    }

    if (filter.injected) {
        parts.emplace_back(filter_origin(filter));
    }

    if (filter.minimum_bytes || filter.maximum_bytes) {
        parts.push_back(size_filter_text());
    }

    if (!bookmarks_only && !filter.excluded.empty()) {
        parts.push_back(to_string(filter.excluded.size()) + " hidden types");
    }

    string summary;

    for (const auto& part : parts) {
        if (!summary.empty()) {
            summary += "; ";
        }

        summary += part;
    }

    return summary;
}

vector<string> TuiModel::filter_details() const {
    ostringstream detail;
    detail << "Name contains: " << (filter.name.empty() ? "any name" : filter.name) << '\n';
    detail << "Packet ID: " << (filter.identifier ? identifier_text(*filter.identifier) : "any ID") << '\n';
    detail << "Direction: " << filter_direction(filter) << '\n';
    detail << "Source: " << filter_origin(filter) << '\n';
    detail << "Payload size: " << size_filter_text() << '\n';
    detail << "Hidden types (Live only): " << (filter.excluded.empty() ? "none" : exclusions_text()) << "\n\n";
    detail << "Filters combine. All conditions must match.\nOnly the displayed list changes; traffic and file capture continue.\n\n";
    detail << (bookmarks_only ? "Pinned packet memory: " : "History memory: ") << history.retained << " packets / " << history.retained_bytes << " bytes.\n";

    if (bookmarks_only) {
        detail << "Pins are not saved to disk and expire when their session closes.\n";
    } else {
        detail << "Evicted from history: " << history.evicted << ". Skipped by retention limits: " << history.skipped << ".\n";
    }

    detail << "The live list shows at most 100 packets / 1 MiB from the newest matching entries.\n";
    detail << "c2s means client to server; s2c means server to client.\nHidden types affect Live only. IDs accept values such as c2s:0x34 or s2c:0x26.\n";
    detail << "Blank name, ID, size or hidden-types input clears that filter.\nUse the buttons below; Ctrl+F or Esc returns to packet details.";

    return wrap_terminal_lines(detail.str(), 4096);
}

string TuiModel::type_description(const PacketHistoryExclusion& type) const {
    const auto* current = session ? find_session(*session) : nullptr;
    string text = type.direction ? (*type.direction == PacketDirection::ClientToServer ? "c2s " : "s2c ") : "both ";
    text += identifier_text(type.identifier);

    if (current && current->protocol) {
        const MinecraftPacket packet{type.identifier, {}};

        if (type.direction) {
            text += " " + packet_name(packet, {*current->protocol, ProtocolState::Play, *type.direction});
        } else {
            text += " | c2s: " + packet_name(packet, {*current->protocol, ProtocolState::Play, PacketDirection::ClientToServer});
            text += " | s2c: " + packet_name(packet, {*current->protocol, ProtocolState::Play, PacketDirection::ServerToClient});
        }
    }

    return text;
}

vector<TuiAction> TuiModel::packet_sections() const {
    return {
        {"1 Live", '1', true, packet_view == TuiPacketView::Live},
        {"2 Hidden", '2', true, packet_view == TuiPacketView::Hidden},
        {"3 Watchlist", '3', true, packet_view == TuiPacketView::Watchlist},
        {"4 Catalog", '4', true, packet_view == TuiPacketView::Catalog}
    };
}

TuiPage TuiModel::render_packet_types(size_t rows) const {
    const bool hidden = packet_view == TuiPacketView::Hidden;
    const auto& types = hidden ? filter.excluded : watches;
    TuiPage page;
    page.resizable = true;
    page.title = hidden ? "Packets | Hidden types" : "Packets | Watchlist";
    page.status = connection_status();
    page.status.push_back("Play type rules | Shared across sessions | Kept until this workbench closes");
    page.sections = packet_sections();
    page.primary.title = string(hidden ? "Hidden types" : "Watched types") + " | " + to_string(types.size()) + "/32";
    page.primary.wrap = false;
    page.primary.selectable = !types.empty();

    if (!types.empty()) {
        page.primary.selected = selected_type;
    }

    for (size_t index = 0; index < types.size(); ++index) {
        page.primary.lines.push_back(string(index == selected_type ? "> " : "  ") + type_description(types[index]));
        const auto current = session ? find_session(*session) : nullptr;

        if (types[index].direction && current && current->protocol) {
            tui_highlight_packet(
                page.primary, index, packet_name({
                    types[index].identifier,
                    {}}, {*current->protocol,
                    ProtocolState::Play,
                    *types[index].direction
                }));
        }
    }

    if (types.empty()) {
        page.primary.lines = {hidden ? "No hidden packet types." : "No watched packet types."};
    }

    page.secondary.title = hidden ? "Hidden type controls" : "Watchlist controls";
    string detail;

    if (selected_type < types.size()) {
        detail = type_description(types[selected_type]) + "\n\n";
    }

    detail += hidden
                  ? "These types are excluded from Live only. This is a rule list, not a stream of hidden packets.\n\nr restores the selected type; c restores all. Other Live filters still apply.\nHidden types remain available in Watchlist and pinned packets."
                  : "Select a type and press Enter to follow its retained traffic. Hidden types and Live filters do not restrict watched traffic.\n\nFrom Live, w adds the selected packet type. W edits the type list directly.\nr removes the selected type; c clears the watchlist.\nWatching uses the existing bounded history, not a separate capture buffer.";
    detail +=
        "\n\nx edits hidden types; W edits watched types. IDs can be qualified as c2s:0x34 or s2c:0x26; bare IDs match both directions.\n\nRules use Play packet IDs for the selected session's protocol. Names are unknown without a known protocol.\nNo forwarding, interception or file capture settings are changed.";
    page.secondary.lines = wrap_terminal_lines(detail, 4096);
    page.secondary.offset = detail_offset;
    page.stacked = true;

    page.message = message;
    page.shortcuts = {"c2s: client to server | s2c: server to client | Tab changes connection"};

    if (hidden) {
        page.actions = {
            {"r Show selected", 'r', !types.empty()},
            {"c Show all", 'c', !types.empty()},
            {"x Edit hidden", 'x'}
        };
    } else {
        page.actions = {
            {"Enter Open traffic", '\r', !types.empty()},
            {"r Remove type", 'r', !types.empty()},
            {"c Clear watchlist", 'c', !types.empty()},
            {"W Edit watchlist", 'W'}
        };
    }

    page.primary_rows = min({std::max(size_t{1}, types.size()), size_t{6}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

TuiPage TuiModel::render(size_t columns, size_t rows) const {
    if (!packet_list_visible()) {
        return render_packet_types(rows);
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.focused = true;
    page.primary.paused = paused && session && !bookmarks_only;
    page.sections = packet_sections();
    page.title = "Packets | Following live traffic";

    if (bookmarks_only) {
        page.title = "Pinned packets | Temporary session snapshots";
    } else if (paused) {
        page.title = "Packets | View paused; traffic continues";
    }

    if (!session) {
        page.title = sessions.empty() ? "Packets | Waiting for a connection" : "Packets | Choose a connection";
    }

    if (filters_visible) {
        page.title += " | Display filters";
    }

    page.status = connection_status();
    const auto* current = session ? find_session(*session) : nullptr;
    page.status_tones.resize(page.status.size(), TuiTone::Muted);

    if (current && current->ready) {
        page.status_tones.front() = TuiTone::Value;
    }

    const auto summary = filter_summary();

    if (watch_traffic) {
        page.title = paused ? "Packets | Watched traffic paused" : "Packets | Following watched traffic";
        page.status.push_back("Watching: " + type_description(watches[selected_type]));
    } else if (!summary.empty()) {
        page.status.push_back("Filters: " + summary);
    }

    page.primary.title = string(bookmarks_only ? "Pinned packets" : "Latest packets") + " | " + to_string(history.entries.size()) + " shown / " + to_string(history.retained) + " retained";
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.selected = selected;
    page.primary.follow_selection = !paused;

    size_t sequence_width = 3;
    size_t identifier_width = 4;
    size_t size_width = 3;

    for (const auto& entry : history.entries) {
        sequence_width = std::max(sequence_width, to_string(entry.sequence).size());
        identifier_width = std::max(identifier_width, identifier_text(entry.packet.identifier).size());
        size_width = std::max(size_width, to_string(entry.packet.payload.size()).size());
    }

    ostringstream heading;
    heading << "  " << std::setw(static_cast<int>(sequence_width)) << '#' << " DIR " << std::left << std::setw(static_cast<int>(identifier_width)) << "ID" << ' ' << std::right << std::setw(static_cast<int>(size_width + 1)) << "SIZE" << " PACKET";
    page.primary.heading = heading.str();

    for (size_t index = 0; index < history.entries.size(); ++index) {
        page.primary.lines.push_back(packet_row(history.entries[index], index == selected, sequence_width, identifier_width, size_width));
        const size_t direction_column = sequence_width + 3;
        const auto direction_tone = history.entries[index].context.direction == PacketDirection::ClientToServer ? TuiTone::Field : TuiTone::Type;
        page.primary.styles.push_back({{0, direction_column, TuiTone::Muted},
            {direction_column, 3, direction_tone},
            {direction_column + 4, identifier_width, TuiTone::Muted},
            {direction_column + identifier_width + 5, size_width + 1, TuiTone::Value}});

        if (index == selected) {
            page.primary.styles.back().push_back({0, 2, TuiTone::Accent});
        }

        tui_highlight_packet(page.primary, index, packet_name(history.entries[index].packet, history.entries[index].context));
    }

    if (history.entries.empty()) {
        string empty = "No Play packets retained yet.";

        if (!current) {
            empty = "No active Minecraft connection.";
        } else if (bookmarks_only) {
            empty = "No matching pins. Pins expire with their connection.";
        } else if (!current->inspecting) {
            empty = "Forward-only connection: packet inspection unavailable.";
        } else if (current->state != ProtocolState::Play) {
            empty = "Waiting for Play traffic.";
        } else if (watch_traffic) {
            empty = "No retained packets for this watched type.";
        } else if (!summary.empty()) {
            empty = "No packets match these display filters.";
        } else if (paused) {
            empty = "Paused snapshot is empty. Space follows live traffic.";
        }

        page.primary.lines = {move(empty)};
        page.primary.selected.reset();
        page.primary.selectable = false;
    }

    if (!session && sessions.size() > 1) {
        page.primary.title = "Available connections | Tab to choose";
        page.primary.lines.clear();
        page.primary.heading.clear();

        for (size_t index = 0; index < sessions.size(); ++index) {
            page.primary.lines.push_back(to_string(index + 1) + ". " + sessions[index].connection_label());
        }
    }

    page.stacked = columns < 110;
    page.primary_columns = columns * 55 / 100;
    page.secondary.title = filters_visible ? "Display filters" : "Packet details";
    page.secondary.lines = filters_visible ? filter_details() : packet_details();
    page.secondary.offset = detail_offset;
    page.secondary.styles.resize(page.secondary.lines.size());

    if (!filters_visible) {
        for (size_t row = 0; row < page.secondary.lines.size(); ++row) {
            auto& line = page.secondary.lines[row];
            line = terminal_text(line, 4096);
            auto& styles = page.secondary.styles[row];
            styles = tui_packet_field_styles(line, TuiTone::Accent);

            if (
                line.size() >= 10 &&
                line.substr(0, 8).find_first_not_of("0123456789abcdef") == string::npos &&
                line.substr(8, 2) == "  "
            ) {
                styles.push_back({0, 10, TuiTone::Muted});
                styles.push_back({10, line.size() - 10, TuiTone::Data});
            } else if (line.starts_with("Payload preview")) {
                page.secondary.divider_row = row;
                styles.push_back({0, line.size(), TuiTone::Muted});
            } else if (line.starts_with("Undecoded bytes:")) {
                styles.push_back({0, line.size(), TuiTone::Muted});
            }
        }
    }

    page.message = message;
    page.shortcuts = {bookmarks_only ? "Pins expire on disconnect | Arrows select | { } details" : "Enter/double-click inspects | Arrows select | { } details"};

    const bool has_packet = !history.entries.empty();
    const bool pinned = has_packet && is_bookmarked(history.entries[selected].sequence);
    page.actions = {
        {"n New draft", 'n', has_packet},
        {"u Bytes", 'u', has_packet},
        {"Ctrl+F Filters", TERMINAL_KEY_FILTERS},
        {pinned ? "b Unpin" : "b Pin", 'b', has_packet},
        {bookmarks_only ? "B All packets" : "B Pinned", 'B'},
        {"h Hide type", 'h', has_packet},
        {"w Watch type", 'w', has_packet}
    };

    if (!bookmarks_only) {
        page.actions.insert(page.actions.begin(), {paused ? "Space Follow live" : "Space Pause", ' '});
    }

    if (watch_traffic) {
        std::erase_if(page.actions, [](const TuiAction& action) {
            return action.key == TERMINAL_KEY_FILTERS || action.key == 'B';
        });
        page.actions.push_back({"Enter Inspect", '\r', !history.entries.empty(), false, false, true});
        page.shortcuts = {"Arrows select | { } details | Esc returns to Watchlist"};
    }

    if (filters_visible) {
        page.shortcuts.front() = "Filters combine; only this list changes. Traffic and file capture continue.";
        page.actions = {
            {"/ Name", '/'},
            {"f Packet ID", 'f'},
            {"d Direction", 'd'},
            {"o Source", 'o'},
            {"z Size range", 'z'},
            {"x Hidden types", 'x'},
            {"h Hide selected type", 'h', !history.entries.empty()},
            {"a Clear filters", 'a'},
            {"Ctrl+F Done", TERMINAL_KEY_FILTERS}
        };
    }

    const size_t panel_rows = tui_panel_rows(page, rows);
    page.primary_rows = std::min({std::max(size_t{1}, page.primary.lines.size() + 1), size_t{8}, std::max(size_t{1}, panel_rows / 2)});

    return page;
}

}
