// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/CaptureBrowser.hpp"

#include "control/PacketInspection.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/localization/Localization.hpp"
#include "ui/workspaces/TuiCaptureFiles.hpp"

#include <boost/asio/signal_set.hpp>
#include <ftxui/component/component.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <sstream>
#include <utility>

namespace m1tmc {

using ftxui::Renderer;
using std::clamp;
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
constexpr size_t MAXIMUM_HEX_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_TEXT_FILTER_CHARACTERS = 128;

string lower(string text) {
    for (char& value : text) {
        if (value >= 'A' && value <= 'Z') {
            value += 'a' - 'A';
        }
    }

    return text;
}

}

CaptureBrowser::CaptureBrowser(CaptureIndex& index, CaptureInspectionOptions options, CaptureFileAccess files)
    : index(index), options(std::move(options)), files(std::move(files)), action_bar([this](unsigned char value) { key(value); }) {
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

        if (
            options.identifier &&
            *options.identifier != entry.identifier &&
            options.identifier != entry.result_identifier &&
            options.identifier != entry.replacement_identifier
        ) {
            continue;
        }

        if (options.event && *options.event != CaptureIndex::event_name(entry.event)) {
            continue;
        }

        if (!name_filter.empty() && !lower(indexed_name(entry)).contains(name_filter)) {
            continue;
        }

        const bool hidden = std::ranges::any_of(hidden_types, [&entry](const auto& type) {
            return type.identifier == entry.identifier && type.context.protocol_version == entry.context.protocol_version &&
                   type.context.state == entry.context.state && type.context.direction == entry.context.direction;
        });

        if (hidden) {
            continue;
        }

        if (options.hex) {
            candidates.push_back(position);
        } else {
            matches.push_back(position);
            analysis.add(entry.observation());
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

    current = std::move(*record);

    if (!current->original && current->replacement) {
        payload_variant = CapturePayloadSelection::Replacement;
    }

    if (options.hex) {
        const auto result = search_capture_bytes(*current, *options.hex, options.payload_selection);

        if (result.match) {
            details.push_back(community_messages().text("tui.capturebrowser.hex_match_payload_offset", {{"match_source", string(capture_payload_name(result.match->source))}, {"match_offset", to_string(result.match->offset)}}));
            payload_variant = result.match->source;
        }
    }

    std::istringstream description(describe_capture_record(*current, index.entries()[matches[selected]].location.line));
    string line;

    while (std::getline(description, line)) {
        details.push_back(std::move(line));
    }

    if (comparison_view) {
        refresh_comparison();
    }
}

std::expected<CapturedPacketSnapshot, string> CaptureBrowser::selected_snapshot() const {
    if (!current || matches.empty()) {
        return std::unexpected(community_messages().text("tui.capturebrowser.no_readable_packet_selected"));
    }

    return snapshot_capture_packet(*current, payload_variant, index.name(), index.entries()[matches[selected]].location.line);
}

void CaptureBrowser::refresh_comparison() {
    comparison.clear();
    detail_offset = 0;

    if (!baseline) {
        comparison.push_back(community_messages().text("tui.capturebrowser.pin_a_baseline_with_b_first"));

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
        comparison.push_back(std::move(line));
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
        text_input.reset();
        message = community_messages().text("tui.workspace.filter_edit_cancelled");

        return;
    }

    if (searching) {
        searching = false;
        search_cancelled = true;
        message = community_messages().text("tui.capturebrowser.hex_search_cancelled_results_and_statistics_are_partial_change");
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

    if (const auto step = terminal_vertical_step(sequence)) {
        navigate(*step);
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
        message = text_input.error();
    }
}

void CaptureBrowser::apply_input() {
    if (!text_input.ready()) {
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

            options.hex = std::move(*parsed);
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
        message = community_messages().text("tui.capturebrowser.this_lifecycle_record_has_no_packet_payload");

        return;
    }

    if (!packet->payload) {
        message = community_messages().text("tui.capturebrowser.metadata_only_payload_bytes_were_not_recorded");

        return;
    }

    const PacketHistoryEntry entry{current->sequence, current->context, {packet->identifier, *packet->payload}, false};
    const string label = community_messages().text("tui.capturebrowser.offline", {{"capture_payload_name_payload_variant", string(capture_payload_name(payload_variant))}});

    if (!inspector.open(index.entries()[matches[selected]].session + 1, entry, label)) {
        message = community_messages().text("tui.capturebrowser.byte_inspector_supports_up_to_64_kib_decoded_details");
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

        input.clear();

        if (editing == Input::Name) {
            input = name_filter;
        } else if (editing == Input::PacketId && options.identifier) {
            input = packet_id(*options.identifier);
        }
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
            message = community_messages().text("tui.capturebrowser.hidden_type_limit_reached_x_clears_hidden_types");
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
            baseline = std::move(*selected);
            message = community_messages().text("tui.capturebrowser.pinned_baseline_l_b_replaces_it_b_clears_it", {{"baseline_line", to_string(baseline->line)}, {"baseline_variant", string(capture_payload_name(baseline->variant))}});

            if (comparison_view) {
                refresh_comparison();
            }
        }
    } else if (value == 'B') {
        baseline.reset();
        comparison.clear();
        comparison_view = false;
        message = community_messages().text("tui.capturebrowser.baseline_cleared");
    } else if (value == 'c') {
        if (!baseline) {
            message = community_messages().text("tui.capturebrowser.pin_a_baseline_with_b_first");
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
        message = community_messages().text("tui.capturebrowser.offline_captures_are_read_only_editing_interception_and_sending");
    }

    return false;
}

int run_capture_browser(const CaptureInspectionOptions& options, std::ostream&, std::ostream& errors) {
    if (!TerminalUi::supported()) {
        errors << community_messages().text("tui.capturebrowser.offline_tui_requires_an_interactive_terminal_omit_tui_for");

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
        errors << community_messages().text("tui.capturebrowser.offline_browser_failed", {{"reason", error.what()}});

        return 1;
    }
}

}
