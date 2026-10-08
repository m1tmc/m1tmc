#include "ui/CaptureBrowser.hpp"
#include "control/PacketInspection.hpp"

#include <boost/asio/signal_set.hpp>

#include <algorithm>
#include <csignal>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::clamp;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

string lower(string text) {
    for (char& value : text) if (value >= 'A' && value <= 'Z') value += 'a' - 'A';
    return text;
}

string packet_id(std::int32_t id) {
    std::ostringstream output;
    output << "0x" << std::hex << id;
    return output.str();
}

const char* direction(PacketDirection value) { return value == PacketDirection::ClientToServer ? "c2s" : "s2c"; }

}

CaptureBrowser::CaptureBrowser(CaptureIndex& index, CaptureInspectionOptions options) : index(index), options(move(options)) { statistics_view = this->options.statistics; filter(); }

TerminalView CaptureBrowser::view() {
    return {[this](unsigned char value) { return key(value); }, [this](unsigned char value) { paste(value); }, [this] { back(); }, [this](int amount) { navigate(amount); }, [this](size_t columns, size_t rows) { return render(columns, rows); }, [this](string_view sequence) { escape(sequence); }};
}

void CaptureBrowser::filter() {
    matches.clear(); candidates.clear(); analysis = {};
    search_position = search_unavailable = search_errors = 0;
    searching = search_cancelled = false;
    for (size_t position = 0; position < index.entries().size(); ++position) {
        const auto& entry = index.entries()[position];
        if (options.session && *options.session != index.sessions()[entry.session]) continue;
        if (options.direction && *options.direction != entry.context.direction) continue;
        if (options.sequence && *options.sequence != entry.sequence) continue;
        if (options.identifier && *options.identifier != entry.identifier && options.identifier != entry.result_identifier && options.identifier != entry.replacement_identifier) continue;
        if (options.event && *options.event != CaptureIndex::event_name(entry.event)) continue;
        if (!name_filter.empty() && !lower(packet_name({entry.identifier, {}}, entry.context)).contains(name_filter)) continue;
        bool hidden = false;
        for (size_t id = 0; id < hidden_ids.size(); ++id) {
            const auto& context = hidden_contexts[id];
            if (entry.identifier == hidden_ids[id] && context.protocol_version == entry.context.protocol_version && context.direction == entry.context.direction) { hidden = true; break; }
        }
        if (!hidden) {
            if (options.hex) candidates.push_back(position);
            else { matches.push_back(position); analysis.add(entry.observation()); }
        }
    }
    searching = options.hex && !candidates.empty();
    selected = detail_offset = 0;
    inspector.close();
    load();
}

void CaptureBrowser::advance_search() {
    if (!searching) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
    size_t batch = 0;
    const bool empty = matches.empty();
    while (search_position < candidates.size() && batch++ < 2048) {
        const auto position = candidates[search_position++];
        const auto record = index.load(position);
        if (!record) { ++search_errors; message = record.error(); }
        else {
            const auto result = search_capture_bytes(*record, *options.hex, options.payload_selection);
            if (!result.searchable) ++search_unavailable;
            if (result.match) { matches.push_back(position); analysis.add(index.entries()[position].observation()); }
        }
        if (std::chrono::steady_clock::now() >= until) break;
    }
    searching = search_position < candidates.size();
    if (empty && !matches.empty()) load();
}

void CaptureBrowser::load() {
    current.reset(); details.clear(); comparison.clear(); detail_offset = 0; payload_variant = 0;
    if (matches.empty()) return;
    auto record = index.load(matches[selected]);
    if (!record) { details.push_back(record.error()); message = record.error(); return; }
    current = move(*record);
    if (!current->original && current->replacement) payload_variant = 2;
    if (options.hex) {
        const auto result = search_capture_bytes(*current, *options.hex, options.payload_selection);
        if (result.match) {
            details.push_back("Hex match: " + string(capture_payload_name(result.match->source)) + " payload offset " + to_string(result.match->offset));
            payload_variant = result.match->source == CapturePayloadSelection::Original ? 0 : result.match->source == CapturePayloadSelection::Result ? 1 : 2;
        }
    }
    std::istringstream description(describe_capture_record(*current, index.entries()[matches[selected]].location.line));
    string line;
    while (std::getline(description, line)) details.push_back(move(line));
    if (comparison_view) refresh_comparison();
}

std::expected<CapturedPacketSnapshot, string> CaptureBrowser::selected_snapshot() const {
    if (!current || matches.empty()) return std::unexpected("No readable packet selected.");
    const auto variant = payload_variant == 0 ? CapturePayloadSelection::Original : payload_variant == 1 ? CapturePayloadSelection::Result : CapturePayloadSelection::Replacement;
    return snapshot_capture_packet(*current, variant, index.name(), index.entries()[matches[selected]].location.line);
}

void CaptureBrowser::refresh_comparison() {
    comparison.clear(); detail_offset = 0;
    if (!baseline) { comparison.push_back("Pin a baseline with b first."); return; }
    const auto selected = selected_snapshot();
    if (!selected) { comparison.push_back(selected.error()); return; }
    std::istringstream text(compare_captured_packets(*baseline, *selected));
    string line;
    while (std::getline(text, line)) comparison.push_back(move(line));
}

const CapturedPacket* CaptureBrowser::payload() const {
    if (!current) return nullptr;
    if (payload_variant == 0) return current->original ? &*current->original : nullptr;
    if (payload_variant == 1) return current->result_is_original && current->original ? &*current->original : current->result ? &*current->result : nullptr;
    return current->replacement ? &*current->replacement : nullptr;
}

void CaptureBrowser::back() {
    if (editing) { editing = 0; input.clear(); input_overflow = false; message = "Filter edit cancelled."; return; }
    if (searching) { searching = false; search_cancelled = true; message = "Hex search cancelled; results and statistics are partial. Change a filter to search again."; }
    else message.clear();
    inspector.close(); detail_view = help_view = statistics_view = comparison_view = false; detail_offset = 0;
}

void CaptureBrowser::navigate(int amount) {
    if (editing) return;
    if (inspector.visible) { inspector.key(amount < 0 ? (amount == -1 ? 'k' : '[') : (amount == 1 ? 'j' : ']')); return; }
    if (detail_view || help_view || statistics_view || comparison_view) { detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + amount, 0LL, 100000LL)); return; }
    if (matches.empty()) return;
    selected = static_cast<size_t>(clamp(static_cast<long long>(selected) + amount, 0LL, static_cast<long long>(matches.size() - 1)));
    message.clear();
    load();
}

void CaptureBrowser::escape(string_view sequence) {
    if (inspector.visible) { inspector.escape(sequence); return; }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") navigate(-1);
    else if (sequence == "\x1b[B" || sequence == "\x1bOB") navigate(1);
    else if (sequence == "\x1b[5~") navigate(-10);
    else if (sequence == "\x1b[6~") navigate(10);
}

void CaptureBrowser::paste(unsigned char value) {
    if (!editing || value < 32 || value > 126) return;
    if (input.size() >= (editing == 'p' ? 1024U : 128U) || input_overflow) { input_overflow = true; message = "Filter input too long. Ctrl+U clears; Esc cancels."; return; }
    input += static_cast<char>(value);
}

void CaptureBrowser::apply_input() {
    if (input_overflow) return;
    if (editing == 'p') {
        if (input.empty()) options.hex.reset();
        else {
            auto parsed = parse_capture_byte_pattern(input);
            if (!parsed) { message = parsed.error(); return; }
            options.hex = move(*parsed);
        }
    } else if (editing == '/') name_filter = lower(input);
    else if (input.empty()) options.identifier.reset();
    else {
        const vector<string_view> arguments{"capture", "--packet", input};
        const auto parsed = parse_capture_inspection_options(arguments);
        if (!parsed) { message = parsed.error(); return; }
        options.identifier = parsed->identifier;
    }
    editing = 0; input.clear(); message.clear(); filter();
}

bool CaptureBrowser::key(unsigned char value) {
    if (editing) {
        if (value == '\n' || value == '\r') apply_input();
        else if (value == 21) { input.clear(); input_overflow = false; message.clear(); }
        else if (value == 127 || value == 8) { if (!input.empty()) input.pop_back(); }
        else paste(value);
        return false;
    }
    if (value == 'q' || value == 4) return true;
    if (inspector.visible) {
        if (value == 'u') inspector.close(); else inspector.key(value);
        return false;
    }
    if (value == '?') { help_view = !help_view; statistics_view = comparison_view = false; detail_offset = 0; return false; }
    if (value == 'i') { statistics_view = !statistics_view; help_view = comparison_view = false; detail_offset = 0; return false; }
    if (value == 'j') navigate(1);
    else if (value == 'k') navigate(-1);
    else if (value == '[' || value == ']') detail_offset = static_cast<size_t>(clamp(static_cast<long long>(detail_offset) + (value == '[' ? -5 : 5), 0LL, 100000LL));
    else if (help_view) return false;
    else if (value == '\n' || value == '\r') { detail_view = !detail_view; statistics_view = comparison_view = false; detail_offset = 0; }
    else if (value == 'f' || value == '/' || value == 'p') { editing = value; input.clear(); input_overflow = false; message.clear(); }
    else if (value == 'd') {
        if (!options.direction) options.direction = PacketDirection::ClientToServer;
        else if (*options.direction == PacketDirection::ClientToServer) options.direction = PacketDirection::ServerToClient;
        else options.direction.reset();
        filter();
    } else if (value == '\t') {
        const auto& sessions = index.sessions();
        const auto found = options.session ? std::find(sessions.begin(), sessions.end(), *options.session) : sessions.end();
        if (!options.session && !sessions.empty()) options.session = sessions.front();
        else if (found != sessions.end() && found + 1 != sessions.end()) options.session = *(found + 1);
        else options.session.reset();
        options.sequence.reset();
        filter();
    } else if (value == 'o') {
        if (!options.event) options.event = CaptureIndex::event_name(0);
        else {
            unsigned int event = 0;
            while (event < 5 && CaptureIndex::event_name(event) != *options.event) ++event;
            if (event >= 4) options.event.reset(); else options.event = CaptureIndex::event_name(event + 1);
        }
        filter();
    } else if (value == 'w') {
        options.payload_selection = static_cast<CapturePayloadSelection>((static_cast<unsigned int>(options.payload_selection) + 1) % 4);
        filter();
    } else if (value == 'a') {
        options.session.reset(); options.direction.reset(); options.identifier.reset(); options.sequence.reset(); options.event.reset();
        options.hex.reset(); options.payload_selection = CapturePayloadSelection::Any;
        hidden_contexts.clear(); hidden_ids.clear(); name_filter.clear(); filter();
    } else if (value == 'h' && !matches.empty()) {
        if (hidden_ids.size() >= 256) message = "Hidden type limit reached; x clears hidden types.";
        else { const auto& entry = index.entries()[matches[selected]]; hidden_contexts.push_back(entry.context); hidden_ids.push_back(entry.identifier); filter(); }
    } else if (value == 'x') { hidden_contexts.clear(); hidden_ids.clear(); filter(); }
    else if (value == 'b') {
        auto selected = selected_snapshot();
        if (!selected) message = selected.error();
        else {
            baseline = move(*selected);
            message = "Pinned baseline L" + to_string(baseline->line) + " " + string(capture_payload_name(baseline->variant)) + ". b replaces it; B clears it.";
            if (comparison_view) refresh_comparison();
        }
    } else if (value == 'B') {
        baseline.reset(); comparison.clear(); comparison_view = false;
        message = "Baseline cleared.";
    } else if (value == 'c') {
        if (!baseline) message = "Pin a baseline with b first.";
        else {
            comparison_view = !comparison_view;
            statistics_view = help_view = false;
            if (comparison_view) refresh_comparison();
        }
    } else if (value == 'v') {
        for (int attempt = 0; attempt < 3; ++attempt) { payload_variant = (payload_variant + 1) % 3; if (payload()) break; }
        if (comparison_view) refresh_comparison();
    } else if (value == 'u') {
        const auto* packet = payload();
        if (!packet) message = "This lifecycle record has no packet payload.";
        else if (!packet->payload) message = "Metadata only: payload bytes were not recorded.";
        else if (!inspector.open(index.entries()[matches[selected]].session + 1, {current->sequence, current->context, {packet->identifier, *packet->payload}, false}, "offline " + string(payload_variant == 0 ? "original" : payload_variant == 1 ? "result" : "replacement"))) message = "Byte inspector supports up to 64 KiB; decoded details remain available.";
    } else if (value == 'e' || value == 'E' || value == 's' || value == 'n' || value == 't') message = "Offline captures are read-only. Editing, interception and sending are unavailable.";
    return false;
}

vector<string> CaptureBrowser::render(size_t columns, size_t rows) {
    advance_search();
    if (columns < 80 || rows < 24) return {"m1tmc | OFFLINE CAPTURE | resize terminal to at least 80x24 | q quit"};
    rows = min(rows, size_t{70});
    const size_t width = min(columns - 1, size_t{199});
    vector<string> screen(rows);
    screen[0] = "m1tmc | OFFLINE CAPTURE | READ ONLY | " + string(baseline ? "baseline L" + to_string(baseline->line) + " " + string(capture_payload_name(baseline->variant)) + " | " : "") + index.name();
    screen[1] = "Indexed " + to_string(index.entries().size()) + "/" + to_string(index.stats().records) + " valid | invalid " + to_string(index.stats().invalid) + " | matches " + to_string(matches.size()) + (index.limited() || index.stats().io_error ? " | INCOMPLETE INDEX" : " | reopen to refresh");
    screen[2] = "Session " + options.session.value_or("all") + " | " + (options.direction ? direction(*options.direction) : "both") + " | ID " + (options.identifier ? packet_id(*options.identifier) : "all") + " | name " + (name_filter.empty() ? "all" : name_filter) + " | hidden " + to_string(hidden_ids.size());
    screen[3] = "Event " + (options.event ? options.event->substr(12) : "all") + " | seq " + (options.sequence ? to_string(*options.sequence) : "all") + " | byte view: " + (payload_variant == 0 ? "original" : payload_variant == 1 ? "result" : "replacement");
    size_t detail_start = 4;
    if (options.hex) screen[3] = "Hex " + string(capture_payload_name(options.payload_selection)) + " (" + to_string(options.hex->bytes.size()) + "B)" + " | checked " + to_string(search_position) + "/" + to_string(candidates.size()) + " | unavailable " + to_string(search_unavailable) + " | read errors " + to_string(search_errors) + (searching ? " | SEARCHING (Esc stops)" : search_cancelled ? " | CANCELLED/PARTIAL" : search_errors ? " | INCOMPLETE" : " | complete");
    if (!detail_view && !help_view && !statistics_view && !comparison_view) {
        const size_t list_rows = min(size_t{10}, (rows - 10) / 2);
        const size_t start = selected >= list_rows ? selected - list_rows + 1 : 0;
        for (size_t row = 0; row < list_rows && start + row < matches.size(); ++row) {
            const auto& entry = index.entries()[matches[start + row]];
            screen[4 + row] = string(start + row == selected ? "> " : "  ") + "L" + to_string(entry.location.line) + " S" + to_string(entry.session + 1) + " #" + to_string(entry.sequence) + " " + direction(entry.context.direction) + " " + packet_id(entry.identifier) + " " + packet_name({entry.identifier, {}}, entry.context) + " " + to_string(entry.payload_size) + "B " + (entry.has_payload ? "full " : "no-bytes ") + string(CaptureIndex::event_name(entry.event).substr(12));
        }
        if (matches.empty()) screen[4] = "No matching indexed records. a clears filters; ? shows help and read diagnostics.";
        detail_start += list_rows;
        screen[detail_start++] = "--- Selected record | Enter expands | [ ] scroll details | v payload variant ---";
    }
    vector<string> content = comparison_view ? comparison : statistics_view ? analysis.lines(0, 4096) : details;
    if (comparison_view && content.empty()) content.push_back("No readable packet selected for comparison.");
    if (statistics_view) {
        content.insert(content.begin(), "STATISTICS | matching indexed records" + string(searching || search_cancelled || search_errors ? " | PARTIAL SEARCH" : ""));
        if (analysis.incomplete()) content.insert(content.begin() + 1, "Analysis group/counter limit reached; see the table footer for details.");
        if (index.limited() || index.stats().invalid || index.stats().io_error) content.insert(content.begin() + 1, "Capture has invalid/unindexed records; these statistics cover the readable indexed subset.");
    }
    if (help_view) {
        content = {
            "OFFLINE CAPTURE: no sockets, agent, Minecraft session or send commands.",
            "Arrows/j/k select; PgUp/PgDn page; Enter toggles full record details.",
            "[ ] scroll details; Esc cancels input first, otherwise returns to the list.",
            "Tab cycles sessions (including all); d cycles direction; o cycles event type.",
            "f filters packet ID (decimal or 0xHEX); / searches original packet names.",
            "ID filters match original/result/replacement IDs; filters combine with AND.",
            "h hides selected original ID for its version/direction; x clears hidden types.",
            "a clears every filter; blank input clears that filter. Ctrl+U clears input.",
            "i opens packet statistics for current matches, including metadata captures.",
            "p searches hexadecimal byte pairs (e.g. 00 05), 1..256 bytes; blank clears.",
            "w cycles hex-search scope: any / original / result / replacement.",
            "Search scans in batches; unavailable bytes and read errors are counted.",
            "Esc stops a running search; partial results remain clearly labelled.",
            "Search excludes packet IDs/framing and reports the first matching payload offset.",
            "v chooses original/result/replacement bytes; u opens the byte inspector.",
            "b pins the chosen variant as a baseline snapshot; B clears it.",
            "c compares baseline vs selection; v also changes the right variant there.",
            "The baseline survives filters and session switches; b replaces it explicitly.",
            "Comparison: byte offsets are positional, not insertion/deletion alignment.",
            "Named fields are compared only for matching context/ID and complete layouts.",
            "Byte inspector: arrows/hjkl move, +/- selection length, t toggles endian.",
            "Byte inspector: f selects decoded fields, n/p cycles byte overlaps, i shows candidates.",
            "[xx] highlights full bytes; {xx} highlights packed bits with exact Masks/Bits below.",
            "Bytes above 64 KiB remain decodable but cannot open in the byte inspector.",
            "Metadata captures have no recoverable bytes. Lifecycle records may have none.",
            "Socket write receipts do not confirm Minecraft acceptance.",
            "The file is indexed once. Close and reopen to see newly appended records.",
            "Invalid records are skipped and counted. Index cap: 250000 records / 1024 sessions.",
            "Capture filters and event loss can leave gaps. This is not a completeness check.",
            "q or Ctrl+C exits the browser. The capture file is never written.",
            "Read diagnostics (first 10 invalid records):"
        };
        if (index.problems().empty()) content.push_back("None.");
        else content.insert(content.end(), index.problems().begin(), index.problems().end());
    }
    vector<string> wrapped;
    for (const auto& line : content) {
        if (line.empty()) wrapped.emplace_back();
        for (size_t offset = 0; offset < line.size(); offset += width) wrapped.push_back(line.substr(offset, width));
    }
    const size_t count = rows - detail_start - 3;
    detail_offset = min(detail_offset, wrapped.size() > count ? wrapped.size() - count : 0);
    for (size_t row = 0; row < count && detail_offset + row < wrapped.size(); ++row) screen[detail_start + row] = wrapped[detail_offset + row];
    screen[rows - 3] = message;
    if (editing) screen[rows - 2] = string(editing == '/' ? "Name contains" : editing == 'p' ? "Hex bytes" : "Packet ID") + " (Enter apply, Ctrl+U clear, Esc cancel): " + input;
    else screen[rows - 2] = "Tab session | d direction | f ID | / name | o event | h hide | a clear | ? help";
    screen.back() = "b baseline | c compare | i stats | p hex | w scope | v variant | u bytes | Esc | q";
    if (inspector.visible) screen = inspector.render(move(screen), columns);
    return screen;
}

int run_capture_browser(const CaptureInspectionOptions& options, std::ostream& output, std::ostream& errors) {
    if (!TerminalUi::supported()) { errors << "Offline TUI requires an interactive terminal; omit --tui for text output.\n"; return 1; }
    try {
        output << "Indexing capture (up to 250000 records)...\n" << std::flush;
        CaptureIndex index(options.path);
        const auto opened = index.open();
        if (!opened) { errors << opened.error() << '\n'; return 1; }
        CaptureBrowser browser(index, options);
        boost::asio::io_context context;
        boost::asio::signal_set signals(context, SIGINT, SIGTERM);
        signals.async_wait([&](const boost::system::error_code&, int) { context.stop(); });
        TerminalUi terminal(context, browser.view());
        terminal.start();
        context.run();
        terminal.stop();
        return index.stats().invalid || index.stats().io_error || index.limited() ? 2 : 0;
    } catch (const std::exception& error) { errors << "Offline browser failed: " << error.what() << '\n'; return 1; }
}

}
