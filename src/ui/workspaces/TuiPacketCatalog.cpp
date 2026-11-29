// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiPacketCatalog.hpp"

#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace m1tmc {

using std::clamp;
using std::find_if;
using std::int32_t;
using std::max;
using std::min;
using std::nullopt;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

string phase_name(optional<ProtocolState> phase) {
    if (!phase) {
        return "All";
    }

    switch (*phase) {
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

string direction_name(optional<PacketDirection> direction) {
    if (!direction) {
        return "Both";
    }

    return *direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
}

string entry_label(const PacketCatalogEntry& entry) {
    ostringstream text;
    text << phase_name(entry.context.state) << ' ' << direction_name(entry.context.direction) << " 0x" << std::hex << entry.identifier << ' ' << entry.name;

    return text.str();
}

string lowercase(string text) {
    for (char& character : text) {
        if (character >= 'A' && character <= 'Z') {
            character += 'a' - 'A';
        }
    }

    return text;
}

}

void TuiPacketCatalog::refresh(const vector<SessionSnapshot>& sessions, optional<uint64_t> selected_session) {
    const auto current = find_if(sessions.begin(), sessions.end(), [selected_session](const auto& item) { return item.number == selected_session; });
    session = current == sessions.end() ? nullopt : optional<SessionSnapshot>{*current};

    if (following_session && session) {
        protocol = session->protocol;
    }

    if (protocol != loaded_protocol) {
        rebuild();
    }
}

void TuiPacketCatalog::rebuild() {
    loaded_protocol = protocol;
    entries = protocol ? packet_catalog(*protocol) : vector<PacketCatalogEntry>{};
    filter_entries();
}

void TuiPacketCatalog::filter_entries() {
    matches.clear();
    const auto needle = lowercase(query);

    for (size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];

        if (
            (!phase || *phase == entry.context.state) &&
            (!direction || *direction == entry.context.direction) &&
            lowercase(entry_label(entry)).contains(needle)
        ) {
            matches.push_back(index);
        }
    }

    selected = 0;
    detail_offset = 0;
}

bool TuiPacketCatalog::set_search(string_view text) {
    if (text.size() > 64 || terminal_text(text, text.size()) != text) {
        message = "Search must contain printable UTF-8 text within 64 bytes.";

        return false;
    }

    query = text;
    filter_entries();
    message.clear();

    return true;
}

bool TuiPacketCatalog::set_protocol(string_view text) {
    int32_t number = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);

    if (
        text.empty() ||
        parsed.ec != std::errc{} ||
        parsed.ptr != text.data() + text.size() ||
        !get_protocol_definition(number)
    ) {
        message = "Choose a supported protocol number. The supported list is in the details pane.";

        return false;
    }

    protocol = number;
    following_session = false;
    rebuild();
    message = "Browsing protocol " + to_string(number) + "; this does not change the connection protocol.";

    return true;
}

void TuiPacketCatalog::follow_session() {
    following_session = true;

    if (session) {
        protocol = session->protocol;
        rebuild();
    }

    message = "Following the selected connection protocol when available.";
}

void TuiPacketCatalog::set_phase(ProtocolState state) {
    phase = state;
    filter_entries();
}

void TuiPacketCatalog::select_packet(PacketDirection direction, int32_t identifier) {
    for (size_t index = 0; index < matches.size(); ++index) {
        const auto& entry = entries[matches[index]];

        if (entry.context.direction == direction && entry.identifier == identifier) {
            selected = index;

            return;
        }
    }
}

void TuiPacketCatalog::cycle_phase() {
    if (!phase) {
        phase = ProtocolState::Handshake;
    } else if (*phase == ProtocolState::Play) {
        phase.reset();
    } else {
        phase = static_cast<ProtocolState>(static_cast<int>(*phase) + 1);
    }

    filter_entries();
    message.clear();
}

void TuiPacketCatalog::cycle_direction() {
    if (!direction) {
        direction = PacketDirection::ClientToServer;
    } else if (*direction == PacketDirection::ClientToServer) {
        direction = PacketDirection::ServerToClient;
    } else {
        direction.reset();
    }

    filter_entries();
    message.clear();
}

void TuiPacketCatalog::clear_filters() {
    query.clear();
    phase.reset();
    direction.reset();
    filter_entries();
    message = "Catalog search, state and direction filters cleared.";
}

void TuiPacketCatalog::navigate(int offset) {
    const auto next = static_cast<long long>(selected) + offset;
    selected = static_cast<size_t>(clamp(next, 0LL, matches.empty() ? 0LL : static_cast<long long>(matches.size() - 1)));
    detail_offset = 0;
}

void TuiPacketCatalog::scroll_to(size_t offset) {
    detail_offset = offset;
}

void TuiPacketCatalog::scroll(int offset) {
    detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + offset, 0LL, 8192LL));
}

const PacketCatalogEntry* TuiPacketCatalog::selected_packet() const {
    return selected < matches.size() ? &entries[matches[selected]] : nullptr;
}

bool TuiPacketCatalog::can_create_draft() const {
    const auto entry = selected_packet();

    return entry &&
        session &&
        session->state == ProtocolState::Play &&
        entry->context.state == ProtocolState::Play &&
        session->protocol == entry->context.protocol_version;
}

const string& TuiPacketCatalog::search_text() const {
    return query;
}

string TuiPacketCatalog::protocol_text() const {
    return protocol ? to_string(*protocol) : string{};
}

TuiPage TuiPacketCatalog::render(size_t columns, size_t rows, const vector<string>& connection_status) const {
    TuiPage page;
    page.resizable = true;
    page.title = "Packets | Catalog";
    page.status = connection_status;
    const auto definition = protocol ? get_protocol_definition(*protocol) : nullptr;
    page.status.push_back("Reference: " + (protocol ? to_string(*protocol) : string("unknown")) + (definition ? " (" + string(definition->releases) + ')' : "") + (following_session ? " | Following connection" : " | Manual reference"));
    page.status.push_back("State: " + phase_name(phase) + " | Direction: " + direction_name(direction) + (query.empty() ? "" : " | Search: " + query));
    page.primary.title = "Known packet types | " + to_string(matches.size()) + "/" + to_string(entries.size());
    page.primary.wrap = false;
    page.primary.selectable = !matches.empty();

    if (!matches.empty()) {
        page.primary.selected = selected;
    }

    for (const auto index : matches) {
        page.primary.lines.push_back(entry_label(entries[index]));
        tui_highlight_packet(page.primary, page.primary.lines.size() - 1, entries[index].name);
    }

    if (matches.empty()) {
        page.primary.lines = {entries.empty() ? "No catalog for this protocol." : "No packet types match. Use a to clear filters."};
    }

    const auto entry = selected_packet();
    vector<string> detail;
    bool template_available = false;

    if (entry) {
        detail.push_back(entry_label(*entry));
        detail.push_back("Protocol " + to_string(entry->context.protocol_version) + " | Destination: " + (entry->context.direction == PacketDirection::ClientToServer ? "server" : "client"));
        detail.push_back("n creates a Repeater draft from a retained example.");
        const auto packet = make_packet_template(*entry);
        template_available = packet.has_value();
        detail.push_back(packet ? "t creates a " + to_string(packet->payload.size()) + "-byte editable template. Review its defaults before sending." : packet.error());
        detail.push_back("Templates require review: IDs, coordinates and other values are not supplied by the connection.");

        if (!can_create_draft()) {
            detail.push_back("Creating a draft requires a matching active Play connection.");
        }

        detail.push_back("");
        detail.push_back("Field layout:");
        const auto fields = packet_catalog_structure(*entry);
        detail.insert(detail.end(), fields.begin(), fields.end());
    }

    detail.push_back("");
    detail.push_back("Coverage: all bundled Play names; other states list the core packets known to this engine, not their complete protocol inventories.");
    detail.push_back("Layouts may contain runtime conditions or opaque data. A known type is not a guarantee that every field can be edited.");
    detail.push_back("Protocol browsing changes only this reference. Retained examples come from the selected connection and ignore Live filters.");
    detail.push_back("Search matches names, state, direction or hex ID. p selects a protocol; P follows the selected connection again.");
    string supported = "Supported protocol numbers:";

    for (const auto& item : supported_protocols()) {
        supported += " " + to_string(item.version);
    }

    detail.push_back(supported);
    page.stacked = columns < 110;
    page.primary_columns = columns * 45 / 100;
    page.secondary.title = "Packet type and structure";
    page.secondary.lines = detail;
    page.secondary.offset = detail_offset;
    page.message = message;
    page.shortcuts = {"Reference only | Drafts stay local; sending still requires confirmation"};
    page.actions = {
        {"/ Search", '/'},
        {"s State", 's'},
        {"d Direction", 'd'},
        {"p Protocol", 'p'},
        {"P Follow connection", 'P'},
        {"a Clear filters", 'a'},
        {"n From retained", 'n', can_create_draft()},
        {"t Create template", 't', can_create_draft() && template_available}
    };
    page.primary_rows = min({max(size_t{1}, matches.size()), size_t{8}, max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

}
