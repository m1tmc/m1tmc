// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/CaptureBrowser.hpp"

#include "control/PacketInspection.hpp"
#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/components/TuiLayout.hpp"

#include <boost/asio/signal_set.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using ftxui::Element;
using ftxui::Event;
using ftxui::flex;
using ftxui::Mouse;
using ftxui::Render;
using ftxui::Renderer;
using ftxui::Screen;
using ftxui::separator;
using ftxui::vbox;
using ftxui::Dimension::Fixed;
using std::clamp;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr auto SEARCH_BATCH_TIME_LIMIT = std::chrono::milliseconds(25);
constexpr size_t MAXIMUM_SEARCH_BATCH_RECORDS = 2048;
constexpr long long MAXIMUM_DETAIL_OFFSET = 100000;
constexpr size_t MAXIMUM_HIDDEN_PACKET_TYPES = 256;
constexpr size_t MAXIMUM_ANALYSIS_DISPLAY_LINES = 4096;
constexpr size_t MAXIMUM_HEX_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_TEXT_FILTER_CHARACTERS = 128;
constexpr size_t CAPTURE_EVENT_PREFIX_CHARACTERS = 12;

string lower(string text) {
    for (char& value : text) {
        if (value >= 'A' && value <= 'Z') {
            value += 'a' - 'A';
        }
    }
    return text;
}

string packet_id(std::int32_t id) {
    std::ostringstream output;
    output << "0x" << std::hex << id;
    return output.str();
}

const char* direction(PacketDirection value) {
    return value == PacketDirection::ClientToServer ? "c2s" : "s2c";
}

string indexed_name(const CaptureIndexEntry& entry) {
    const auto name = packet_name({entry.identifier, {}}, entry.context);
    return name == "unknown" && !entry.name.empty() ? entry.name : name;
}

string phase_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake: return "Handshake";
        case ProtocolState::Status: return "Status";
        case ProtocolState::Login: return "Login";
        case ProtocolState::Configuration: return "Configuration";
        case ProtocolState::Play: return "Play";
    }
    return "Unknown phase";
}

}

CaptureBrowser::CaptureBrowser(CaptureIndex& index, CaptureInspectionOptions options, CaptureFileAccess files)
    : index(index), options(move(options)), files(move(files)), action_bar([this](unsigned char value) { key(value); }) {
    root = Renderer(action_bar.component(), [this] { return screen_view(); });
    statistics_view = this->options.statistics;
    filter();
}

TerminalView CaptureBrowser::view() {
    TerminalView view;
    view.key = [this](unsigned char value) {
        return key(value);
    };
    view.paste = [this](unsigned char value) {
        paste(value);
    };
    view.back = [this] {
        back();
    };
    view.navigate = [this](int amount) {
        navigate(amount);
    };
    view.render = [this](size_t columns, size_t rows) {
        return render(columns, rows);
    };
    view.escape = [this](string_view sequence) {
        escape(sequence);
    };
    return view;
}

void CaptureBrowser::filter() {
    list_viewports.reveal(displayed.primary, "capture/primary");
    view_dirty = true;
    matches.clear();
    candidates.clear();
    analysis = {};
    search_position = 0;
    search_unavailable = 0;
    search_errors = 0;
    searching = false;
    search_cancelled = false;
    for (size_t position = 0; position < index.entries().size(); ++position) {
        const auto& entry = index.entries()[position];
        if (options.session && *options.session != index.sessions()[entry.session]) {
            continue;
        }
        if (options.direction && *options.direction != entry.context.direction) {
            continue;
        }
        if (options.sequence && *options.sequence != entry.sequence) {
            continue;
        }
        if (options.identifier && *options.identifier != entry.identifier && options.identifier != entry.result_identifier &&
            options.identifier != entry.replacement_identifier) {
            continue;
        }
        if (options.event && *options.event != CaptureIndex::event_name(entry.event)) {
            continue;
        }
        if (!name_filter.empty() && !lower(indexed_name(entry)).contains(name_filter)) {
            continue;
        }
        bool hidden = false;
        for (size_t id = 0; id < hidden_types.size(); ++id) {
            const auto& context = hidden_types[id].context;
            if (entry.identifier == hidden_types[id].identifier && context.protocol_version == entry.context.protocol_version &&
                context.direction == entry.context.direction) {
                hidden = true;
                break;
            }
        }
        if (!hidden) {
            if (options.hex) {
                candidates.push_back(position);
            } else {
                matches.push_back(position);
                analysis.add(entry.observation());
            }
        }
    }
    searching = options.hex && !candidates.empty();
    selected = 0;
    detail_offset = 0;
    inspector.close();
    load();
}

void CaptureBrowser::advance_search() {
    if (!searching) {
        return;
    }
    view_dirty = true;
    const auto until = std::chrono::steady_clock::now() + SEARCH_BATCH_TIME_LIMIT;
    size_t batch = 0;
    const bool empty = matches.empty();
    while (search_position < candidates.size() && batch++ < MAXIMUM_SEARCH_BATCH_RECORDS) {
        const auto position = candidates[search_position++];
        const auto record = index.load(position);
        if (!record) {
            ++search_errors;
            message = record.error();
        } else {
            const auto result = search_capture_bytes(*record, *options.hex, options.payload_selection);
            if (!result.searchable) {
                ++search_unavailable;
            }
            if (result.match) {
                matches.push_back(position);
                analysis.add(index.entries()[position].observation());
            }
        }
        if (std::chrono::steady_clock::now() >= until) {
            break;
        }
    }
    searching = search_position < candidates.size();
    if (empty && !matches.empty()) {
        load();
    }
}

void CaptureBrowser::load() {
    current.reset();
    details.clear();
    comparison.clear();
    detail_offset = 0;
    payload_variant = CapturePayloadSelection::Original;
    if (matches.empty()) {
        return;
    }
    auto record = index.load(matches[selected]);
    if (!record) {
        details.push_back(record.error());
        message = record.error();
        return;
    }
    current = move(*record);
    if (!current->original && current->replacement) {
        payload_variant = CapturePayloadSelection::Replacement;
    }
    if (options.hex) {
        const auto result = search_capture_bytes(*current, *options.hex, options.payload_selection);
        if (result.match) {
            details.push_back("Hex match: " + string(capture_payload_name(result.match->source)) + " payload offset " + to_string(result.match->offset));
            payload_variant = result.match->source;
        }
    }
    std::istringstream description(describe_capture_record(*current, index.entries()[matches[selected]].location.line));
    string line;
    while (std::getline(description, line)) {
        details.push_back(move(line));
    }
    if (comparison_view) {
        refresh_comparison();
    }
}

std::expected<CapturedPacketSnapshot, string> CaptureBrowser::selected_snapshot() const {
    if (!current || matches.empty()) {
        return std::unexpected("No readable packet selected.");
    }
    return snapshot_capture_packet(*current, payload_variant, index.name(), index.entries()[matches[selected]].location.line);
}

void CaptureBrowser::refresh_comparison() {
    comparison.clear();
    detail_offset = 0;
    if (!baseline) {
        comparison.push_back("Pin a baseline with b first.");
        return;
    }
    const auto selected = selected_snapshot();
    if (!selected) {
        comparison.push_back(selected.error());
        return;
    }
    std::istringstream text(compare_captured_packets(*baseline, *selected));
    string line;
    while (std::getline(text, line)) {
        comparison.push_back(move(line));
    }
}

const CapturedPacket* CaptureBrowser::payload() const {
    if (!current) {
        return nullptr;
    }
    return capture_payload(*current, payload_variant);
}

void CaptureBrowser::back() {
    list_viewports.cancel_drag();
    view_dirty = true;
    if (editing != Input::None) {
        editing = Input::None;
        input.clear();
        input_overflow = false;
        text_input.reset();
        message = "Filter edit cancelled.";
        return;
    }
    if (searching) {
        searching = false;
        search_cancelled = true;
        message = "Hex search cancelled; results and statistics are partial. Change a filter to search again.";
    } else {
        message.clear();
    }
    inspector.close();
    detail_view = false;
    help_view = false;
    statistics_view = false;
    comparison_view = false;
    detail_offset = 0;
}

void CaptureBrowser::navigate(int amount) {
    list_viewports.reveal(displayed.primary, "capture/primary");
    view_dirty = true;
    if (editing != Input::None) {
        return;
    }
    if (inspector.visible) {
        unsigned char key = amount == 1 ? 'j' : ']';
        if (amount < 0) {
            key = amount == -1 ? 'k' : '[';
        }
        inspector.key(key);
        return;
    }
    if (detail_view || help_view || statistics_view || comparison_view) {
        detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + amount, 0LL, MAXIMUM_DETAIL_OFFSET));
        return;
    }
    if (matches.empty()) {
        return;
    }
    selected = static_cast<size_t>(clamp(static_cast<long long>(selected) + amount, 0LL, static_cast<long long>(matches.size() - 1)));
    message.clear();
    load();
}

void CaptureBrowser::escape(string_view sequence) {
    if (sequence.starts_with("\x1b[<")) {
        mouse(sequence);
        return;
    }
    list_viewports.cancel_drag();
    inspector.cancel_drag();
    view_dirty = true;
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    } else if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
    }
}

void CaptureBrowser::paste(unsigned char value) {
    view_dirty = true;
    if (editing == Input::None) {
        return;
    }
    const size_t limit = editing == Input::Hex ? MAXIMUM_HEX_FILTER_CHARACTERS : MAXIMUM_TEXT_FILTER_CHARACTERS;
    text_input.append(input, value, limit, editing == Input::Hex ? TuiTextLines::Whitespace : TuiTextLines::Single);
    if (text_input.failed()) {
        input_overflow = true;
        message = text_input.error();
    }
}

void CaptureBrowser::apply_input() {
    if (input_overflow || !text_input.ready()) {
        message = text_input.error();
        return;
    }
    if (editing == Input::Hex) {
        if (input.empty()) {
            options.hex.reset();
        } else {
            auto parsed = parse_capture_byte_pattern(input);
            if (!parsed) {
                message = parsed.error();
                return;
            }
            options.hex = move(*parsed);
        }
    } else if (editing == Input::Name) {
        name_filter = lower(input);
    } else if (input.empty()) {
        options.identifier.reset();
    } else {
        const vector<string_view> arguments{"capture", "--packet", input};
        const auto parsed = parse_capture_inspection_options(arguments);
        if (!parsed) {
            message = parsed.error();
            return;
        }
        options.identifier = parsed->identifier;
    }
    editing = Input::None;
    input.clear();
    message.clear();
    filter();
}

void CaptureBrowser::cycle_session() {
    const auto& sessions = index.sessions();
    const auto found = options.session ? std::find(sessions.begin(), sessions.end(), *options.session) : sessions.end();
    if (!options.session && !sessions.empty()) {
        options.session = sessions.front();
    } else if (found != sessions.end() && found + 1 != sessions.end()) {
        options.session = *(found + 1);
    } else {
        options.session.reset();
    }
    options.sequence.reset();
    filter();
}

void CaptureBrowser::cycle_event() {
    if (!options.event) {
        options.event = CaptureIndex::event_name(0);
    } else {
        unsigned int event = 0;
        while (event < 5 && CaptureIndex::event_name(event) != *options.event) {
            ++event;
        }
        if (event >= 4) {
            options.event.reset();
        } else {
            options.event = CaptureIndex::event_name(event + 1);
        }
    }
    filter();
}

void CaptureBrowser::cycle_payload() {
    for (int attempt = 0; attempt < 3; ++attempt) {
        switch (payload_variant) {
            case CapturePayloadSelection::Original:
                payload_variant = CapturePayloadSelection::Result;
                break;
            case CapturePayloadSelection::Result:
                payload_variant = CapturePayloadSelection::Replacement;
                break;
            default:
                payload_variant = CapturePayloadSelection::Original;
                break;
        }
        if (payload()) {
            break;
        }
    }
    if (comparison_view) {
        refresh_comparison();
    }
}

void CaptureBrowser::clear_filters() {
    options.session.reset();
    options.direction.reset();
    options.identifier.reset();
    options.sequence.reset();
    options.event.reset();
    options.hex.reset();
    options.payload_selection = CapturePayloadSelection::Any;
    hidden_types.clear();
    name_filter.clear();
    filter();
}

void CaptureBrowser::open_byte_inspector() {
    const CapturedPacket* packet = payload();
    if (!packet) {
        message = "This lifecycle record has no packet payload.";
        return;
    }
    if (!packet->payload) {
        message = "Metadata only: payload bytes were not recorded.";
        return;
    }
    const PacketHistoryEntry entry{current->sequence, current->context, {packet->identifier, *packet->payload}, false};
    const string label = "offline " + string(capture_payload_name(payload_variant));
    if (!inspector.open(index.entries()[matches[selected]].session + 1, entry, label)) {
        message = "Byte inspector supports up to 64 KiB; decoded details remain available.";
    }
}

bool CaptureBrowser::key(unsigned char value) {
    inspector.cancel_drag();
    view_dirty = true;
    if (value == TERMINAL_KEY_ESCAPE) {
        back();
        return false;
    }
    if (editing == Input::None && (value == '{' || value == '}')) {
        scroll_details(value == '{' ? -5 : 5);
        return false;
    }
    if (editing != Input::None) {
        if (value == '\n' || value == '\r') {
            apply_input();
        } else if (value == TERMINAL_KEY_CLEAR) {
            input.clear();
            input_overflow = false;
            text_input.reset();
            message.clear();
        } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
            text_input.backspace(input);
        } else {
            paste(value);
        }
        return false;
    }
    if (value == 'q' || value == TERMINAL_KEY_QUIT) {
        return true;
    }
    if ((value == 'O' && files.open) || (value == 'r' && files.reload)) {
        (value == 'O' ? files.open : files.reload)();
        return false;
    }
    if (inspector.visible) {
        if (value == 'u') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return false;
    }
    if (value == '?') {
        help_view = !help_view;
        statistics_view = false;
        comparison_view = false;
        detail_offset = 0;
        return false;
    }
    if (value == 'i') {
        statistics_view = !statistics_view;
        help_view = false;
        comparison_view = false;
        detail_offset = 0;
        return false;
    }
    if (value == 'j') {
        navigate(1);
    } else if (value == 'k') {
        navigate(-1);
    } else if (value == '[' || value == ']') {
        detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + (value == '[' ? -5 : 5), 0LL, MAXIMUM_DETAIL_OFFSET));
    } else if (help_view) {
        return false;
    } else if (value == '\n' || value == '\r') {
        detail_view = !detail_view;
        statistics_view = false;
        comparison_view = false;
        detail_offset = 0;
    } else if (value == 'f' || value == '/' || value == 'p') {
        if (value == 'f') {
            editing = Input::PacketId;
        } else if (value == '/') {
            editing = Input::Name;
        } else {
            editing = Input::Hex;
        }
        input = value == '/' ? name_filter : value == 'f' && options.identifier ? packet_id(*options.identifier) : "";
        input_overflow = false;
        text_input.reset();
        message.clear();
    } else if (value == 'd') {
        if (!options.direction) {
            options.direction = PacketDirection::ClientToServer;
        } else if (*options.direction == PacketDirection::ClientToServer) {
            options.direction = PacketDirection::ServerToClient;
        } else {
            options.direction.reset();
        }
        filter();
    } else if (value == '\t') {
        cycle_session();
    } else if (value == 'o') {
        cycle_event();
    } else if (value == 'w') {
        switch (options.payload_selection) {
            case CapturePayloadSelection::Any:
                options.payload_selection = CapturePayloadSelection::Original;
                break;
            case CapturePayloadSelection::Original:
                options.payload_selection = CapturePayloadSelection::Result;
                break;
            case CapturePayloadSelection::Result:
                options.payload_selection = CapturePayloadSelection::Replacement;
                break;
            case CapturePayloadSelection::Replacement:
                options.payload_selection = CapturePayloadSelection::Any;
                break;
        }
        filter();
    } else if (value == 'a') {
        clear_filters();
    } else if (value == 'h' && !matches.empty()) {
        if (hidden_types.size() >= MAXIMUM_HIDDEN_PACKET_TYPES) {
            message = "Hidden type limit reached; x clears hidden types.";
        } else {
            const auto& entry = index.entries()[matches[selected]];
            hidden_types.push_back({entry.context, entry.identifier});
            filter();
        }
    } else if (value == 'x') {
        hidden_types.clear();
        filter();
    } else if (value == 'b') {
        auto selected = selected_snapshot();
        if (!selected) {
            message = selected.error();
        } else {
            baseline = move(*selected);
            message = "Pinned baseline L" + to_string(baseline->line) + " " + string(capture_payload_name(baseline->variant)) + ". b replaces it; B clears it.";
            if (comparison_view) {
                refresh_comparison();
            }
        }
    } else if (value == 'B') {
        baseline.reset();
        comparison.clear();
        comparison_view = false;
        message = "Baseline cleared.";
    } else if (value == 'c') {
        if (!baseline) {
            message = "Pin a baseline with b first.";
        } else {
            comparison_view = !comparison_view;
            statistics_view = false;
            help_view = false;
            if (comparison_view) {
                refresh_comparison();
            }
        }
    } else if (value == 'v') {
        cycle_payload();
    } else if (value == 'u') {
        open_byte_inspector();
    } else if (value == 'e' || value == 'E' || value == 's' || value == 'n' || value == 't') {
        message = "Offline captures are read-only. Editing, interception and sending are unavailable.";
    }
    return false;
}

string CaptureBrowser::input_label() const {
    if (editing == Input::Name) {
        return "Name contains";
    }
    if (editing == Input::Hex) {
        return "Hex bytes";
    }
    return "Packet ID";
}

string CaptureBrowser::search_status() const {
    if (searching) {
        return " | SEARCHING (Esc stops)";
    }
    if (search_cancelled) {
        return " | CANCELLED/PARTIAL";
    }
    if (search_errors) {
        return " | INCOMPLETE";
    }
    return " | complete";
}

TuiPage CaptureBrowser::page(size_t columns, size_t rows) {
    const size_t width = columns;
    if (inspector.visible) {
        auto page = inspector.render(rows, width);
        return page;
    }
    TuiPage page;
    page.title = "OFFLINE CAPTURE | Read-only | ";
    if (baseline) {
        page.title += "baseline L" + to_string(baseline->line) + ' ' + string(capture_payload_name(baseline->variant)) + " | ";
    }
    page.title += index.name();
    page.status.push_back(to_string(matches.size()) + " matches / " + to_string(index.entries().size()) + " records" +
        (index.limited() || index.stats().io_error ? " | Incomplete index" : "") +
        (index.stats().invalid ? " | " + to_string(index.stats().invalid) + " invalid records (? details)" : ""));
    string filters;
    if (options.session) {
        const auto found = std::ranges::find(index.sessions(), *options.session);
        filters =
            found == index.sessions().end() ? "Unavailable recorded connection" : "Recorded connection " + to_string(found - index.sessions().begin() + 1);
    }
    if (options.direction) {
        filters += " | " + string(direction(*options.direction));
    }
    if (options.identifier) {
        filters += " | ID " + packet_id(*options.identifier);
    }
    if (!name_filter.empty()) {
        filters += " | Name: " + name_filter;
    }
    if (options.event) {
        filters += " | " + options.event->substr(CAPTURE_EVENT_PREFIX_CHARACTERS);
    }
    if (options.sequence) {
        filters += " | Packet #" + to_string(*options.sequence);
    }
    if (!hidden_types.empty()) {
        filters += " | " + to_string(hidden_types.size()) + " hidden types";
    }
    if (!filters.empty()) {
        page.status.push_back("Filters: " + (filters.starts_with(" | ") ? filters.substr(3) : filters));
    }
    if (options.hex) {
        page.status.push_back("Hex " + string(capture_payload_name(options.payload_selection)) + " (" + to_string(options.hex->bytes.size()) + "B) | checked " +
            to_string(search_position) + '/' + to_string(candidates.size()) + " | unavailable " + to_string(search_unavailable) + " | read errors " +
            to_string(search_errors) + search_status());
    }
    vector<string> content = details;
    if (!detail_view && !help_view && !statistics_view && !comparison_view && current && !matches.empty()) {
        const auto& entry = index.entries()[matches[selected]];
        const auto* selected_payload = payload();
        const auto name = !selected_payload ? "No packet payload" : payload_variant == CapturePayloadSelection::Original ? indexed_name(entry) :
            packet_name({selected_payload->identifier, {}}, current->context);
        content = {name + " | " + phase_name(current->context.state) + " | protocol " + to_string(current->context.protocol_version),
            "Recorded connection " + to_string(entry.session + 1) + " | packet #" + to_string(current->sequence) + " | " + direction(current->context.direction),
            entry.timestamp_unix_us <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                ? tui_timestamp(static_cast<std::int64_t>(entry.timestamp_unix_us)) : "Timestamp outside display range",
            "Event: " + string(CaptureIndex::event_name(entry.event).substr(CAPTURE_EVENT_PREFIX_CHARACTERS))};
        if (selected_payload) {
            content.push_back("Payload: " + to_string(selected_payload->payload_size) + " bytes | " + (selected_payload->payload ? "full bytes retained" : "metadata only; bytes unavailable"));
        }
        if (current->event == "play_packet_delivery" || current->event == "play_packet_interception_delivery") {
            content.push_back(entry.written ? "Written to socket." : "Socket write not confirmed. Open delivery details for more information.");
        }
        if (options.hex && !details.empty() && details.front().starts_with("Hex match:")) {
            content.push_back(details.front());
        }
        if (current->fields.value("dropped_events_before", std::uint64_t{0})) {
            content.push_back("Capture reports dropped events before this record. Coverage is incomplete.");
        }
        content.push_back("Enter: complete record and provenance | u: bytes | b: baseline");
    }
    if (comparison_view) {
        content = comparison;
        if (content.empty()) {
            content.push_back("No readable packet selected for comparison.");
        }
    } else if (statistics_view) {
        content = analysis.lines(0, MAXIMUM_ANALYSIS_DISPLAY_LINES);
        content.insert(
            content.begin(), "STATISTICS | matching indexed records" + string(searching || search_cancelled || search_errors ? " | PARTIAL SEARCH" : ""));
        if (analysis.incomplete()) {
            content.insert(content.begin() + 1, "Analysis group/counter limit reached; see the table footer for details.");
        }
        if (index.limited() || index.stats().invalid || index.stats().io_error) {
            content.insert(content.begin() + 1, "Capture has invalid/unindexed records; these statistics cover the readable indexed subset.");
        }
    }
    if (help_view) {
        content = {"OFFLINE CAPTURE: no sockets, agent, Minecraft session or send commands.",
            "O opens another file; r reloads appended/changed data when file controls are available.",
            "Arrows/j/k select; PgUp/PgDn page; Enter toggles full record details.", "Mouse: click rows to select; wheel scrolls the pane under the pointer.",
            "{ / } scroll details, including byte interpretations and packed-bit masks.",
            "[ ] scroll details; Esc cancels input first, otherwise returns to the list.",
            "Tab chooses a recorded connection (or all); d direction; o event type.",
            "f filters packet ID (decimal or 0xHEX); / searches original packet names.",
            "ID filters match original/result/replacement IDs; filters combine with AND.",
            "h hides selected original ID for its version/direction; x clears hidden types.",
            "a clears every filter; blank input clears that filter. Ctrl+U clears input.",
            "i opens packet statistics for current matches, including metadata captures.",
            "p searches hexadecimal byte pairs (e.g. 00 05), 1..256 bytes; blank clears.", "w cycles hex-search scope: any / original / result / replacement.",
            "Search scans in batches; unavailable bytes and read errors are counted.", "Esc stops a running search; partial results remain clearly labelled.",
            "Search excludes packet IDs/framing and reports the first matching payload offset.",
            "v chooses original/result/replacement bytes; u opens the byte inspector.", "b pins the chosen variant as a baseline snapshot; B clears it.",
            "c compares baseline vs selection; v also changes the right variant there.",
            "The baseline survives filters and session switches; b replaces it explicitly.",
            "Comparison: byte offsets are positional, not insertion/deletion alignment.",
            "Named fields are compared only for matching context/ID and complete layouts.",
            "Byte inspector: arrows/hjkl move, +/- selection length, t toggles endian.",
            "Byte inspector: f selects decoded fields, n/p cycles byte overlaps, i shows candidates.",
            "[xx] highlights full bytes; {xx} highlights packed bits with exact Masks/Bits below.",
            "Bytes above 64 KiB remain decodable but cannot open in the byte inspector.",
            "Metadata captures have no recoverable bytes. Lifecycle records may have none.", "Socket write receipts do not confirm Minecraft acceptance.",
            "The file is a snapshot. Reload to see newly appended records; filters/baseline reset.",
            "Invalid records are skipped and counted. Index cap: 250000 records / 1024 sessions.",
            "Capture filters and event loss can leave gaps. This is not a completeness check.",
            "q or Ctrl+C exits the browser. The capture file is never written.", "Read diagnostics (first 10 invalid records):"};

        if (index.problems().empty()) {
            content.push_back("None.");
        } else {
            content.insert(content.end(), index.problems().begin(), index.problems().end());
        }
    }
    page.stacked = width < 110;
    page.primary.title = "Recorded packets";
    page.primary.wrap = false;
    page.message = message;
    page.shortcuts = {"Arrows select | { } details | Tab recorded connection | Esc back"};
    page.actions = {{"Enter Details", '\r'}, {"u Bytes", 'u'}, {"/ Name", '/'}, {"f ID", 'f'}, {"p Find bytes", 'p'}, {"i Statistics", 'i'}, {"? Help", '?'}};
    if (!detail_view && !help_view && !statistics_view && !comparison_view) {
        page.actions.push_back({"v Packet variant", 'v', current && (current->result || current->replacement)});
        page.actions.push_back({"b Pin baseline", 'b', payload() != nullptr});
        page.actions.push_back({"c Compare", 'c', baseline.has_value()});
        if (!filters.empty() || options.hex) {
            page.actions.push_back({"a Clear filters", 'a'});
        }
    }
    if (editing != Input::None) {
        const string label = input_label() + ": ";
        const size_t available = width > label.size() + 1 ? width - label.size() - 1 : 0;
        page.prompt = label + tui_text_tail(input, available) + '_';
        page.shortcuts = {"Enter apply | Ctrl+U clear | Esc cancel"};
        page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
    }
    if (!detail_view && !help_view && !statistics_view && !comparison_view) {
        const size_t visible = page.stacked ? min(size_t{4}, std::max(size_t{1}, tui_panel_rows(page, rows) / 3)) : tui_panel_rows(page, rows);
        page.primary_rows = visible;
        page.primary.selected = selected;
        page.primary.selectable = true;
        page.primary.total_rows = matches.size();
        list_viewports.apply(page.primary, "capture/primary");
        const size_t first = tui_list_first_row(page.primary, visible, matches.size());
        page.primary.line_offset = first;
        for (size_t row = first; row < matches.size() && row - first < visible; ++row) {
            const auto& entry = index.entries()[matches[row]];
            page.primary.lines.push_back("#" + to_string(entry.sequence) + ' ' + direction(entry.context.direction) + ' ' + packet_id(entry.identifier) + ' ' +
                indexed_name(entry) + ' ' + to_string(entry.payload_size) + "B " + (entry.has_payload ? "full " : "no-bytes ") +
                string(CaptureIndex::event_name(entry.event).substr(CAPTURE_EVENT_PREFIX_CHARACTERS)) +
                (index.sessions().size() > 1 && !options.session ? " | recorded connection " + to_string(entry.session + 1) : ""));
        }
        if (matches.empty()) {
            if (index.entries().empty()) {
                page.primary.lines = {"No valid packet records were indexed."};
                content = {
                    index.stats().lines == 0 ? "This capture file is empty." : "No supported capture records were found. Use ? Help for line diagnostics.",
                    "Choose a m1tmc JSONL capture with one packet/event record per line.",
                    "Metadata captures can be browsed; they do not contain recoverable packet bytes."};
            } else {
                page.primary.lines = {"No matching indexed records. a clears filters."};
                content = {"No records match the current session, event and packet filters.", "a clears all filters; O chooses another capture file."};
            }
            page.primary.selectable = false;
        }
        page.secondary.title = "Selected packet | " + string(capture_payload_name(payload_variant));
        page.secondary.lines = content;
        page.secondary.offset = detail_offset;
        page.primary_columns = width / 3;
    } else {
        page.primary.title = "Capture details";
        page.primary.lines = content;
        page.primary.wrap = true;
        page.primary.selected.reset();
        page.primary.offset = detail_offset;
    }
    if (detail_view || statistics_view || comparison_view || help_view) {
        page.actions = {{"Esc Back", TERMINAL_KEY_ESCAPE}, {"u Bytes", 'u'}, {"v Variant", 'v'}, {"b Baseline", 'b'}, {"c Compare", 'c'}, {"i Statistics", 'i'},
            {"? Help", '?'}};
        if (help_view) {
            page.actions = {{"Esc Back", TERMINAL_KEY_ESCAPE}, {"? Close help", '?'}};
        }
        if (editing != Input::None) {
            page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
        }
    }
    if (matches.empty()) {
        for (auto& action : page.actions) {
            if (action.key == '\r' || action.key == 'u' || action.key == 'b' || action.key == 'c' || action.key == 'v') {
                action.enabled = editing != Input::None;
            }
        }
    }
    if (editing == Input::None) {
        if (files.open) {
            page.actions.push_back({"O Open capture", 'O'});
        }
        if (files.reload) {
            page.actions.push_back({"r Reload capture", 'r'});
        }
        if (files.home) {
            page.shortcuts.back() = "Arrows select | { } details | F10 Home | q close capture";
        }
    }
    return page;
}

Element CaptureBrowser::screen_view() {
    const size_t reserved = action_bar.rows(render_columns) + 1;
    const size_t content_rows = render_rows > reserved ? render_rows - reserved : 1;
    return vbox({tui_page_body(displayed, render_columns, content_rows, &areas) | flex, separator(), action_bar.render(render_columns)});
}

string CaptureBrowser::render(size_t columns, size_t rows) {
    drawable = false;
    advance_search();
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        list_viewports.cancel_drag();
        inspector.cancel_drag();
        return "m1tmc | OFFLINE CAPTURE | resize terminal to at least 80x24 | q quit";
    }
    columns = min(columns - 1, MAXIMUM_TERMINAL_COLUMNS - 1);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);
    if (columns != render_columns || rows != render_rows) {
        inspector.cancel_drag();
        render_columns = columns;
        render_rows = rows;
        view_dirty = true;
    }
    if (view_dirty) {
        const size_t previous_rows = action_bar.rows(columns) + 1;
        displayed = page(columns, rows > previous_rows ? rows - previous_rows : 1);
        action_bar.set(displayed.actions);
        const size_t current_rows = action_bar.rows(columns) + 1;
        if (current_rows != previous_rows) {
            displayed = page(columns, rows > current_rows ? rows - current_rows : 1);
            action_bar.set(displayed.actions);
        }
        view_dirty = false;
    }
    auto screen = Screen::Create(Fixed(static_cast<int>(columns)), Fixed(static_cast<int>(rows)));
    Render(screen, root->Render());
    list_viewports.remember(displayed.primary, areas.primary, "capture/primary");
    list_viewports.remember(displayed.secondary, areas.secondary, "capture/secondary");
    if (inspector.visible) {
        auto& panel = displayed.secondary.title.empty() ? displayed.primary : displayed.secondary;
        const auto& area = displayed.secondary.title.empty() ? areas.primary : areas.secondary;
        inspector.scroll_to(area.first_row);
        panel.offset = area.first_row;
    } else if (!displayed.secondary.title.empty()) {
        detail_offset = areas.secondary.first_row;
        displayed.secondary.offset = detail_offset;
    } else {
        detail_offset = areas.primary.first_row;
        displayed.primary.offset = detail_offset;
    }
    drawable = true;
    return screen.ToString();
}

void CaptureBrowser::scroll_details(int amount) {
    if (editing != Input::None) {
        return;
    }
    const auto& area = displayed.secondary.title.empty() ? areas.primary : areas.secondary;
    const size_t offset = area.scroll_offset(amount);
    if (inspector.visible) {
        inspector.scroll_to(offset);
    } else {
        detail_offset = offset;
    }
    view_dirty = true;
}

void CaptureBrowser::mouse(string_view sequence) {
    if (!drawable) {
        return;
    }
    auto mouse = decode_terminal_mouse(sequence, render_columns, render_rows);
    if (!mouse) {
        list_viewports.cancel_drag();
        inspector.cancel_drag();
        return;
    }
    if (inspector.mouse(areas, *mouse)) {
        view_dirty = true;
        return;
    }
    if (!view_dirty && inspector.visible && mouse->button == Mouse::Left && mouse->motion == Mouse::Pressed &&
        !mouse->meta && !mouse->control && inspector.select_at(displayed, areas, mouse->x, mouse->y, mouse->shift)) {
        view_dirty = true;
        return;
    }
    if (editing == Input::None && (list_viewports.mouse(displayed.primary, areas.primary, *mouse, "capture/primary") ||
            list_viewports.mouse(displayed.secondary, areas.secondary, *mouse, "capture/secondary"))) {
        view_dirty = true;
        return;
    }
    if (mouse->button == Mouse::WheelUp || mouse->button == Mouse::WheelDown) {
        if (mouse->motion != Mouse::Pressed || editing != Input::None || view_dirty) {
            return;
        }
        const int amount = mouse->button == Mouse::WheelUp ? -1 : 1;
        if (areas.secondary.box.Contain(mouse->x, mouse->y) && areas.secondary.visible_rows > 0) {
            scroll_details(amount);
        } else if ((areas.primary.box.Contain(mouse->x, mouse->y) || (areas.primary.track_rows && areas.primary.scrollbar.Contain(mouse->x, mouse->y))) && areas.primary.visible_rows > 0) {
            if (displayed.primary.wrap && !displayed.primary.selectable) {
                scroll_details(amount);
            } else if (tui_selectable_list(displayed.primary)) {
                list_viewports.scroll_to(displayed.primary, areas.primary.scroll_offset(amount), "capture/primary");
                view_dirty = true;
            } else {
                navigate(amount);
            }
        }
        return;
    }
    if (mouse->button == Mouse::Left && mouse->motion == Mouse::Pressed && editing == Input::None && !view_dirty && displayed.primary.selectable &&
        displayed.primary.selected) {
        const auto row = areas.primary.row_at(mouse->x, mouse->y);
        if (row) {
            navigate(static_cast<int>(*row) - static_cast<int>(*displayed.primary.selected));
            return;
        }
    }
    root->OnEvent(Event::Mouse(sequence, *mouse));
}

int run_capture_browser(const CaptureInspectionOptions& options, std::ostream&, std::ostream& errors) {
    if (!TerminalUi::supported()) {
        errors << "Offline TUI requires an interactive terminal; omit --tui for text output.\n";
        return 1;
    }
    try {
        TuiCaptureFiles files(options);
        boost::asio::io_context context;
        boost::asio::signal_set signals(context, SIGINT, SIGTERM);
        signals.async_wait([&](const boost::system::error_code&, int) { context.stop(); });
        TerminalUi terminal(context, files.view());
        terminal.start();
        context.run();
        terminal.stop();
        return files.exit_status();
    } catch (const std::exception& error) {
        errors << "Offline browser failed: " << error.what() << '\n';
        return 1;
    }
}

}
