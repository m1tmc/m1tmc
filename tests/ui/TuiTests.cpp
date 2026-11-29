// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TerminalTestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/ExperimentScript.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketInterception.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "ui/terminal/TerminalLogView.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/workspaces/TuiScripts.hpp"

#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <thread>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;

using m1tmc::DraftAction;
using m1tmc::DraftCommand;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::DraftWorkspaceSnapshot;
using m1tmc::PacketDirection;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryEntry;
using m1tmc::PacketHistoryFilter;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::terminal_text;
using m1tmc::TerminalUi;
using m1tmc::TuiModel;
using m1tmc::TuiPacketView;
using std::byte;
using std::expected;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

PlayPacketEvent packet(std::uint64_t sequence, PacketDirection direction, std::int32_t identifier, std::size_t bytes = 2) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, direction};
    event.original.identifier = identifier;
    event.original.payload.assign(bytes, byte{0});
    return event;
}

bool contains_line(const vector<string>& lines, string_view text) {
    return std::any_of(lines.begin(), lines.end(), [text](const string& line) { return line.find(text) != string::npos; });
}

void test_live_snapshot_retention() {
    PacketHistory history(32, 4096);
    for (std::uint64_t sequence = 1; sequence <= 32; ++sequence) {
        history.record(packet(sequence, PacketDirection::ClientToServer, 0x34));
    }
    unsigned reads = 0;
    const auto read = [&](auto, const auto& filter) {
        ++reads;
        return history.snapshot(filter);
    };
    const vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    TuiModel model;
    model.refresh(sessions, read);
    model.move_selection(9);
    const auto selected = model.history.entries[model.selected].sequence;
    model.toggle_bookmark();
    for (std::uint64_t sequence = 33; sequence <= 2048; ++sequence) {
        history.record(packet(sequence, PacketDirection::ClientToServer, 0x34));
        if (sequence % 64 == 0) {
            model.refresh(sessions, read);
        }
    }
    require(reads == 1 && model.paused && model.history.entries[model.selected].sequence == selected,
        "A paused selection must remain stable while high-volume ingestion evicts its source from retained history.");
    require(!history.find(selected) && history.snapshot({}).retained == 32, "Pausing the view must not stop ingestion or bounded retention.");
    model.toggle_pause();
    model.refresh(sessions, read);
    require(model.history.entries.front().sequence == 2048 && model.selected == 0, "Resuming must follow the newest retained packet.");
    model.toggle_bookmarks();
    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == selected,
        "Pins must preserve their snapshot across ordinary history eviction.");
    model.refresh({}, read);
    require(model.history.entries.empty() && !model.session, "Disconnect must release session-bound pinned snapshots.");
}

void test_packet_empty_states() {
    TuiModel model;
    const auto empty = [](auto, const auto&) { return m1tmc::PacketHistorySnapshot{}; };
    model.refresh({}, empty);
    require(contains_line(model.render(120, 30).primary.lines, "No active Minecraft connection"),
        "An empty disconnected list must not imply that observation is running.");
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    model.refresh(sessions, empty);
    require(contains_line(model.render(120, 30).primary.lines, "No Play packets retained yet"),
        "An inspecting Play session must distinguish an unobserved packet list from disconnection.");
    model.toggle_pause();
    require(contains_line(model.render(120, 30).primary.lines, "Paused snapshot is empty"), "An empty paused snapshot must explain how to resume.");
    model.set_name_filter("missing");
    model.refresh(sessions, empty);
    require(contains_line(model.render(120, 30).primary.lines, "No packets match"), "Filtered emptiness must remain distinct from missing observations.");
    sessions.front().inspecting = false;
    model.refresh(sessions, empty);
    require(contains_line(model.render(120, 30).primary.lines, "inspection unavailable"), "A relay session must not promise decoded packet observation.");
}

void test_model() {
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    history.record(packet(2, PacketDirection::ClientToServer, 0x34));
    auto read = [&history](auto, const auto& filter) {
        return history.snapshot(filter);
    };
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true},
        {2, ProtocolState::Login, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, false, false}};
    TuiModel model;
    model.refresh(sessions, read);

    require(model.session == 1 && model.history.entries.front().sequence == 2, "The only ready Play connection should be selected automatically.");

    model.move_selection(1);
    history.record(packet(3, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);

    require(model.paused && model.render(120, 30).primary.paused && model.history.entries[model.selected].sequence == 1, "Navigation must freeze the view while traffic continues.");

    model.move_selection(9999);

    require(model.selected == 1, "Selection must stop at the last displayed row.");

    model.move_selection(-9999);

    require(model.selected == 0, "Selection must stop at the first displayed row.");

    model.toggle_pause();
    model.refresh(sessions, read);

    require(!model.paused && !model.render(120, 30).primary.paused && model.history.entries.front().sequence == 3, "Resuming should follow the latest packet.");
    require(model.set_packet_filter("0x34") && model.filter.identifier == 52, "Hex packet filters should work.");
    require(!model.set_packet_filter("0x") && model.filter.identifier == 52, "Invalid filters must preserve the current filter.");
    require(!model.set_packet_filter("-1") && !model.set_packet_filter("2147483648"), "Invalid packet ID ranges must be rejected.");

    model.cycle_direction();

    require(model.filter.direction == PacketDirection::ClientToServer, "Direction cycle should start with c2s.");

    model.cycle_direction();

    require(model.filter.direction == PacketDirection::ServerToClient, "Direction cycle should include s2c.");

    model.cycle_direction();

    require(!model.filter.direction, "Direction cycle should return to both.");
    require(model.set_packet_filter("all") && !model.filter.identifier, "All must clear the ID filter.");

    model.next_session();

    require(model.session == 2 && !model.paused && model.history.entries.empty(), "Changing sessions must discard the old view.");

    model.refresh(sessions, read);
    model.toggle_pause();
    model.refresh({sessions.front()}, read);

    require(model.session == 1 && !model.paused, "Closing the selected session must clear its paused view.");

    model.refresh({}, read);

    require(!model.session && model.history.entries.empty(), "All session data must be released on closure.");
    require(terminal_text("ok\x1b[2J\n\r\t", 64) == "ok?[2J???", "Terminal controls from displayed data must be neutralized.");
    require(terminal_text("abcdef", 3) == "abc", "Displayed text must respect its width limit.");

    auto concurrent = sessions;
    concurrent.back().state = ProtocolState::Play;
    concurrent.back().ready = true;
    concurrent.back().encrypted = true;
    model.refresh(concurrent, read);
    require(
        !model.session && contains_line(model.connection_status(), "Choose a connection"), "Several compatible connections must require an explicit choice.");
    model.next_session();
    model.refresh(concurrent, read);
    require(model.session == 1, "Tab must select a connection without running an action.");
    model.refresh({}, read);
    concurrent.front().number = 99;
    concurrent.front().protocol = 769;
    model.refresh(concurrent, read, 772);
    require(model.session == 2, "Script selection must automatically resolve the only compatible protocol.");
    model.refresh({}, read);
    model.refresh({concurrent.front()}, read);
    require(model.session == 99 && !contains_line(model.connection_status(), "99"),
        "Reconnection must follow the new connection without exposing its internal number.");
    model.refresh(sessions, read);
    const auto screen = render_test_page(model.render(80, 24), 80, 24);

    require(screen.size() == 24, "Screen must fit minimum terminal height.");

    string all;
    for (const auto& line : screen) {
        require(screen_width(line) <= 79 && line.find('\x1b') == string::npos, "Screen content must stay bounded and contain no escape sequences.");

        all += line + '\n';
    }

    require(all.find("slotId: 0") != string::npos && all.find("held_item_slot") != string::npos, "Inspection should include typed fields and packet names.");
    require(render_test_page(model.render(40, 10), 40, 10).front().find("80 columns") != string::npos, "Small terminals must get a resize message.");
}

void test_analysis_filters_and_bookmarks() {
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    auto injected = packet(2, PacketDirection::ClientToServer, 0x34);
    injected.injected = true;
    history.record(injected);
    history.record(packet(3, PacketDirection::ServerToClient, 0x0a));
    PacketHistoryFilter filter;
    filter.name = "HELD_ITEM";

    require(history.snapshot(filter).entries.size() == 2, "Name search must be case-insensitive and match substrings.");

    filter.injected = false;

    require(history.snapshot(filter).entries.front().sequence == 1, "Received origin must exclude injected packets.");

    filter.injected = true;
    filter.minimum_bytes = 2;
    filter.maximum_bytes = 2;

    require(history.snapshot(filter).entries.size() == 1 && history.snapshot(filter).entries.front().sequence == 2,
        "All filters must combine with inclusive byte bounds.");

    filter.direction = PacketDirection::ServerToClient;

    require(history.snapshot(filter).entries.empty(), "Direction must combine with name and origin filters.");

    TuiModel model;
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    PacketHistory evicting(1, 65536);
    auto read = [&evicting](auto, const auto& current) {
        return evicting.snapshot(current);
    };
    evicting.record(packet(1, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);
    model.toggle_bookmark();
    model.toggle_pause();
    evicting.record(packet(2, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);

    require(model.history.entries.front().sequence == 2, "Live history should advance after resuming.");

    model.toggle_bookmarks();

    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == 1, "Bookmarks must survive history eviction.");
    require(model.set_name_filter("keep_alive"), "Name filter should be accepted.");

    model.refresh(sessions, read);

    require(model.history.entries.empty() && model.history.retained == 1, "Filters must hide bookmarks without deleting them.");

    model.clear_filters();
    model.refresh(sessions, read);

    require(model.history.entries.front().sequence == 1, "Clearing filters must restore matching bookmarks.");
    require(model.set_size_filter("2:2"), "Inclusive exact-size filters should work.");
    require(!model.set_size_filter("3:2") && model.filter.minimum_bytes == 2 && model.filter.maximum_bytes == 2,
        "Invalid ranges must not partially change the filter.");
    require(!model.set_size_filter("0:65537") && !model.set_size_filter("-1:2"), "Unsupported bounds must be rejected.");
    require(!model.set_name_filter(string(65, 'x')) && !model.set_name_filter("bad\x1b"), "Search must reject oversized or control-bearing input.");

    model.clear_filters();
    model.toggle_bookmarks();
    sessions.push_back({2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true});
    model.refresh(sessions, read);
    model.next_session();
    evicting.record(packet(1, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);
    model.toggle_bookmark();
    model.refresh({sessions.front()}, read);
    model.toggle_bookmarks();

    require(model.history.entries.size() == 1, "Closing one session must preserve other sessions' bookmarks with the same sequence.");

    model.refresh({}, read);

    require(model.history.entries.empty(), "Bookmarks must expire when their session closes.");

    model.toggle_bookmarks();
    sessions.resize(1);
    for (std::uint64_t sequence = 1; sequence <= 33; ++sequence) {
        evicting.record(packet(sequence, PacketDirection::ClientToServer, 0x777, 0));
        model.paused = false;
        model.refresh(sessions, read);
        model.toggle_bookmark();
    }

    require(model.message.find("limit") != string::npos, "Bookmark count must be bounded.");

    model.toggle_bookmarks();

    require(model.history.entries.size() == 32, "Zero-byte packets must still count toward the bookmark limit.");

    model.refresh({}, read);
    model.toggle_bookmarks();
    for (std::uint64_t sequence = 1; sequence <= 17; ++sequence) {
        evicting.record(packet(sequence, PacketDirection::ClientToServer, 0x777, 65536));
        model.paused = false;
        model.refresh(sessions, read);
        model.toggle_bookmark();
    }
    model.toggle_bookmarks();

    require(model.history.entries.size() == 16 && model.history.retained_bytes == 1048576, "Bookmark payload memory must stay bounded to 1 MiB.");
}

void test_packet_status_and_pane_layout() {
    TuiModel model;
    const auto empty = [](auto, const auto&) {
        return m1tmc::PacketHistorySnapshot{};
    };
    model.refresh({}, empty);

    require(contains_line(model.render(80, 24).secondary.lines, "No connection selected."),
        "The empty packet view must distinguish a missing connection from filters.");

    SessionSnapshot session{1, ProtocolState::Login, {}, false, false};
    model.refresh({session}, empty);
    auto page = model.render(79, 24);

    require(contains_line(model.status_lines(), "Encryption: not enabled") && contains_line(page.status, "Sending: unavailable") &&
            contains_line(page.secondary.lines, "Waiting for Play packets."),
        "Login status must not imply encrypted or send-ready traffic.");

    session.state = ProtocolState::Play;
    session.inspecting = false;
    model.refresh({session}, empty);
    page = model.render(79, 24);

    require(contains_line(page.status, "Forward only") && contains_line(page.secondary.lines, "without packet inspection"),
        "Relay sessions must explain why packet history is unavailable.");

    session.inspecting = true;
    session.encrypted = true;
    session.ready = true;
    session.protocol = 772;
    model.refresh({session}, empty);
    require(model.connection_status().size() == 1, "A single connection must use a compact summary; encryption details remain on Status.");
    m1tmc::TuiPageAreas areas;
    page = model.render(79, 24);
    m1tmc::render_tui_page(page, 79, 24, &areas);

    require(page.stacked && areas.primary.box.y_max < areas.secondary.box.y_min && areas.secondary.visible_rows > 0,
        "A narrow packet view must stack a readable full-width details pane below its list.");

    page = model.render(119, 40);
    m1tmc::render_tui_page(page, 119, 40, &areas);

    require(!page.stacked && areas.primary.box.x_max < areas.secondary.box.x_min && areas.secondary.visible_rows > 0,
        "A wide packet view must preserve independent list and detail panes.");
}

void test_packet_type_views() {
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    for (uint64_t sequence = 2; sequence < 150; ++sequence) {
        history.record(packet(sequence, PacketDirection::ServerToClient, 0x34));
    }
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    auto read = [&history](auto, const auto& filter) {
        return history.snapshot(filter);
    };
    TuiModel model;
    model.refresh(sessions, read);

    require(model.set_watches("c2s:0x34,c2s:0x34,s2c:0x34"), "Watchlist rules must accept directions and deduplicate identical rules.");
    require(model.watches_text() == "c2s:0x34,s2c:0x34", "Same IDs in opposite directions must remain separate watched types.");

    const auto previous = model.watches_text();
    for (const auto* invalid : {"0x34,", "c2s:", "other:12", "-1", "2147483648", "1,,2"}) {
        require(!model.set_watches(invalid) && model.watches_text() == previous, "Invalid watchlist input must preserve all previous rules.");
    }
    string excessive;
    for (int id = 0; id < 33; ++id) {
        excessive += (id == 0 ? "" : ",") + std::to_string(id);
    }

    require(!model.set_watches(excessive) && model.watches_text() == previous, "Watchlist rules must stay bounded without partial updates.");
    require(model.set_exclusions("c2s:0x34") && model.set_packet_filter("0x01"), "Conflicting Live display filters must be accepted independently of watches.");

    model.select_packet_view(TuiPacketView::Hidden);
    model.refresh(sessions, read);
    const auto hidden = model.render(80, 24);

    require(contains_line(hidden.primary.lines, "c2s 0x34 held_item_slot") && hidden.primary.selected.has_value(),
        "Hidden must list type rules using protocol names.");
    require(model.history.entries.empty() && !model.packet_list_visible(), "Hidden must not retain or display a second packet stream.");
    require(contains_line(model.status_lines(), "History counters: open Live"),
        "Type lists must not report their empty packet snapshot as empty retained history.");

    model.toggle_pause();

    require(!model.paused, "Pausing a rule list must do nothing.");

    model.select_packet_view(TuiPacketView::Watchlist);
    model.open_watched_type();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == 1,
        "Watched traffic must filter before snapshot limits, ignoring hidden rules and all Live filters.");

    model.move_selection(0);
    history.record(packet(150, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);

    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == 1, "Watched traffic must pause and preserve the selected packet.");

    model.toggle_pause();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 2 && model.history.entries.front().sequence == 150, "Resuming watched traffic must follow new matching packets.");

    model.watch_selected_type();

    require(model.watches_text() == previous, "Watching an already watched packet type must not duplicate the rule.");

    model.hide_selected_type();

    require(model.history.entries.size() == 2, "Hiding from a watched stream must affect Live only.");
    require(model.back_packet_view() && !model.packet_list_visible(), "Back from watched traffic must restore the type list.");

    model.move_selection(1);
    model.open_watched_type();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 100 && model.history.entries.front().context.direction == PacketDirection::ServerToClient,
        "Watched traffic must distinguish identical IDs in opposite directions and retain normal bounds.");

    model.back_packet_view();
    model.remove_selected_type();

    require(model.watches_text() == "c2s:0x34" && model.render(80, 24).primary.selected == 0, "Removing the final selected row must clamp the rule selection.");

    model.clear_packet_types();
    model.open_watched_type();

    require(!model.packet_list_visible() && model.watches_text().empty(), "Opening an empty watchlist must not start an unrestricted packet stream.");

    model.select_packet_view(TuiPacketView::Hidden);
    model.remove_selected_type();

    require(model.filter.excluded.empty() && model.filter.identifier == 1, "Restoring a hidden type must leave other Live filters intact.");

    model.select_packet_view(TuiPacketView::Live);
    model.clear_filters();
    model.refresh(sessions, read);
    model.watch_selected_type();

    require(model.watches_text() == "c2s:0x34", "Watching a selected live packet must record its direction and ID.");

    model.clear_filters();

    require(model.watches_text() == "c2s:0x34", "Clearing Live filters must not clear the watchlist.");

    model.select_packet_view(TuiPacketView::Watchlist);
    model.open_watched_type();
    model.next_session();
    model.refresh({}, read);

    require(model.history.entries.empty(), "Closing sessions must release watched packet snapshots.");
    require(model.back_packet_view() && contains_line(model.render(80, 24).primary.lines, "c2s 0x34"), "Type rules must remain manageable without a session.");
    require(!contains_line(model.render(80, 24).primary.lines, "held_item_slot"), "Rule names must not be guessed when the session protocol is unknown.");
    require(model.set_watches("0x34") && model.watches_text() == "0x34", "Bare watchlist IDs must match both directions.");

    model.open_watched_type();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 100, "Bare watched IDs must use the bounded matching history in both directions.");
}

void test_exclusions() {
    TuiModel model;

    require(model.set_exclusions("s2c:0x26, c2s:0x1b,52,52"), "Direction-qualified and bare exclusions must parse.");
    require(model.filter.excluded.size() == 3, "Duplicate exclusions must not consume capacity.");

    const auto previous = model.exclusions_text();
    for (const auto* invalid : {"0x26,", "c2s:", "other:12", "-1", "2147483648", "1,,2"}) {
        require(!model.set_exclusions(invalid) && model.exclusions_text() == previous, "Invalid exclusions must preserve the existing filter.");
    }
    string excessive;
    for (int id = 0; id < 33; ++id) {
        excessive += (id == 0 ? "" : ",") + std::to_string(id);
    }

    require(!model.set_exclusions(excessive) && model.exclusions_text() == previous, "Exclusion count must stay bounded without partial updates.");

    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x26));
    history.record(packet(2, PacketDirection::ServerToClient, 0x26));
    history.record(packet(3, PacketDirection::ClientToServer, 0x34));
    history.record(packet(4, PacketDirection::ServerToClient, 0x34));
    const auto filtered = history.snapshot(model.filter);

    require(filtered.entries.size() == 1 && filtered.entries.front().sequence == 1, "Qualified IDs must affect only their direction; bare IDs affect both.");
    require(history.snapshot({}).entries.size() == 4, "Exclusions must not remove packets from retained history.");

    model.clear_filters();
    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    auto read = [&history](auto, const auto& filter) {
        return history.snapshot(filter);
    };
    model.refresh(sessions, read);
    model.toggle_bookmark();
    model.toggle_bookmarks();
    model.hide_selected_type();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 1 && model.history.retained == 1, "Hidden Live types must remain visible in pinned snapshots.");
    require(model.exclusions_text() == "s2c:0x34", "Hide shortcut must capture both direction and ID.");

    model.clear_filters();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 1, "Clearing filters must reveal the bookmark again.");
    require(model.set_exclusions("") && model.filter.excluded.empty(), "Blank input must clear exclusions.");
}

void test_log_view() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    m1tmc::TerminalLogView empty_view;
    const auto empty = render_test_page(empty_view.render(24, log), 80, 24);

    require(std::ranges::any_of(empty, [](const auto& line) { return line.contains("No application output retained yet."); }) &&
            std::ranges::any_of(empty, [](const auto& line) { return line.contains("Application output (all connections)"); }),
        "Empty logs must explain their state and application-wide scope.");

    for (int index = 0; index < 300; ++index) {
        output << "Line " << index << '\n';
    }
    output << string(9000, 'x') << '\n';
    const auto snapshot = log.snapshot();

    require(snapshot.lines.size() == 256 && snapshot.discarded == 45 && snapshot.truncated == 1 && snapshot.lines.back().size() == m1tmc::MAXIMUM_LOG_LINE_CHARACTERS,
        "Log retention must bound both line count and line length.");

    m1tmc::TerminalLogView view;
    view.reset();
    view.navigate(-20, log);
    const auto paused_page = view.render(24, log);
    const auto frozen = render_test_page(paused_page, 120, 24);
    require(paused_page.primary.paused, "Paused logs must use the shared snapshot accent.");

    require(std::ranges::any_of(paused_page.actions, [](const auto& action) { return action.label == "Space Resume live" && action.enabled; }),
        "Paused logs must offer a visible action to resume live output.");

    output << "NEW LOG LINE\n";

    require(render_test_page(view.render(24, log), 120, 24) == frozen, "Scrolled log views must remain stable while logging continues.");

    view.toggle_pause(log);
    require(!view.render(24, log).primary.paused, "Resumed logs must restore their normal accent.");
    const auto live = render_test_page(view.render(24, log), 120, 24);
    string all;
    for (const auto& line : live) {
        all += line;
    }

    require(all.find("NEW LOG LINE") != string::npos && all.find("live tail") != string::npos, "Resuming logs must return to the latest lines.");
}

void test_log_selection_and_severity() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    output << "[INFO] Listener started\n[WARN] Capture is buffered\n[ERROR] Capture failed\n";
    output << "A packet contains the text ERROR: without declaring a log level\n";
    const auto long_line = string(400, 'x') + " END OF OUTPUT";
    output << long_line << '\n';
    m1tmc::TerminalLogView view;
    auto page = view.render(24, log, 120);

    require(page.primary.selectable && page.primary.selected == 4 && page.secondary.lines.front() == long_line,
        "Live logs must select the latest retained line and preserve its complete text in details.");
    require(page.primary.styles[0].front().tone == m1tmc::TuiTone::Field && page.primary.styles[1].front().tone == m1tmc::TuiTone::Modified &&
            page.primary.styles[2].front().tone == m1tmc::TuiTone::Error && page.primary.styles[3].front().tone == m1tmc::TuiTone::Data,
        "Severity must follow explicit prefixes rather than words inside unclassified application output.");

    for (const auto columns : {80, 120, 160}) {
        m1tmc::TuiPageAreas areas;
        m1tmc::render_tui_page(view.render(24, log, columns), columns - 1, 24, &areas);
        require(areas.primary.visible_rows > 0 && areas.secondary.visible_rows > 0,
            "Logs must retain both selectable rows and readable details at supported widths.");
    }
    view.navigate(-2, log);
    page = view.render(24, log, 120);
    for (int index = 0; index < 300; ++index) {
        output << "New line " << index << '\n';
    }
    const auto paused = view.render(24, log, 120);
    require(paused.primary.selected == page.primary.selected && paused.secondary.lines == page.secondary.lines,
        "Selection and complete details must survive new output and live-buffer eviction while paused.");

    view.toggle_pause(log);
    require(view.render(24, log, 120).secondary.lines.front() == "New line 299", "Resuming must select the latest output.");
}

void test_log_filters_and_concurrent_retention() {
    m1tmc::TerminalLog log;
    std::ostream output(&log);
    std::vector<std::thread> writers;
    for (int worker = 0; worker < 4; ++worker) {
        writers.emplace_back([&output, worker] {
            for (int index = 0; index < 200; ++index) {
                std::osyncstream(output) << "[INFO] [Worker] " << worker << ':' << index << " complete\n";
            }
        });
    }
    for (auto& writer : writers) {
        writer.join();
    }
    const auto retained = log.snapshot();
    require(retained.lines.size() == 256 && retained.metadata.size() == retained.lines.size() && retained.discarded == 544 &&
            std::ranges::all_of(retained.lines, [](const auto& line) { return line.starts_with("[INFO] [Worker] ") && line.ends_with(" complete"); }),
        "Concurrent synchronized messages must retain bounded, complete lines with matching timestamps.");
    output << string(6000, 'x') << " LONG MESSAGE END\n";
    m1tmc::TerminalLogView long_view;
    auto long_page = long_view.render(24, log);
    require(long_page.secondary.lines.size() > 1 && long_page.secondary.lines.back().contains("LONG MESSAGE END") &&
            std::ranges::all_of(long_page.secondary.lines, [](const auto& line) { return line.size() <= m1tmc::MAXIMUM_PANEL_LINE_CHARACTERS; }),
        "Messages longer than a presentation line must retain their complete tail for scrolling and Copy.");
    output << "[WARN] [Capture] Buffered output\n[ERROR] [Capture] Disk full\n[ERROR] [Agent] Key missing\n";
    m1tmc::TerminalLogView view;
    view.set_severity('2');
    view.set_filter("CAPTURE");
    auto page = view.render(24, log);
    require(page.primary.lines.size() == 2 && page.secondary.lines.front().contains("Disk full") && view.copy_selection().contains("UTC [ERROR] [Capture]"),
        "Severity and case-insensitive category search must combine, preserving exact selected message copying.");
    view.navigate(-1, log);
    output << "[ERROR] [Capture] Later failure\n";
    require(view.render(24, log).secondary.lines.front().contains("Buffered output"), "Filtering and inspection must remain stable while paused.");
    view.toggle_pause(log);
    view.set_severity('3');
    require(view.render(24, log).primary.lines.size() == 2, "Resuming an error-filtered view must include matching new errors.");
    view.set_filter("missing-value");
    page = view.render(24, log);
    require(!page.primary.selectable && page.primary.lines.front().contains("No retained messages match") && view.copy_selection().empty(),
        "A filtered empty log must not copy a stale selection.");
    require(m1tmc::tui_timestamp(1001000) == "1970-01-01 00:00:01.001 UTC", "Diagnostic timestamps must use a consistent UTC representation.");
}

void test_operational_status_ownership() {
    TuiModel model;
    const auto read = [](auto, const auto&) { return m1tmc::PacketHistorySnapshot{}; };
    SessionSnapshot relay{1, ProtocolState::Login, 772, false, false};
    relay.inspecting = false;
    relay.wire_encrypted = true;
    relay.client_bytes = 123;
    relay.delayed_writes = 2;
    relay.delayed_write_bytes = 64;
    model.refresh({relay}, read);
    auto lines = model.operational_status();
    require(contains_line(lines, "Last observed:") && contains_line(lines, "Encryption: enabled") && contains_line(lines, "current phase unavailable") &&
            contains_line(lines, "this connection: c2s 123 B") && contains_line(lines, "2 writes | 64 B"),
        "Raw encrypted relay status must distinguish wire encryption, last-observed phase, per-connection socket writes and current queued writes.");
    SessionSnapshot next{2, ProtocolState::Play, 773, true, true};
    model.refresh({next}, read);
    lines = model.operational_status();
    require(!contains_line(lines, "123 B") && !contains_line(lines, "Last observed:") && contains_line(lines, "c2s 0 B"),
        "Reconnects must replace old byte counts and unavailable-phase labels with the new connection's values.");
    model.refresh({}, read);
    require(contains_line(model.operational_status(), "No active Minecraft") && !contains_line(model.operational_status(), "Encryption:"),
        "Disconnected status must not retain the previous connection's encryption state.");
}

struct DraftFixture {
    m1tmc::PacketDraftStore store;
    std::deque<m1tmc::DraftSendStatus> sends;
    unsigned int sent = 0;
    std::uint64_t sequence = 100;

    DraftWorkspaceAccess access() {
        DraftWorkspaceAccess result;
        result.snapshot = [this](uint64_t) {
            return DraftWorkspaceSnapshot{store.snapshot(), sends};
        };
        result.create = [this](uint64_t, const PacketHistoryEntry& entry) {
            return store.create(entry);
        };
        result.change = [this](uint64_t, const DraftCommand& command) -> expected<void, string> {
            switch (command.action) {
                case DraftAction::EditField:
                    return store.edit_field(command.id, command.expression);
                case DraftAction::Edit:
                    return store.edit(command.id, command.payload);
                case DraftAction::Reset:
                    return store.reset(command.id);
                case DraftAction::Delete:
                    if (!store.erase(command.id)) {
                        return unexpected("Missing draft.");
                    }
                    return {};
            }
            return unexpected("Unexpected draft action.");
        };
        result.send = [this](uint64_t, uint64_t id) -> expected<uint64_t, string> {
            if (!store.find(id)) {
                return unexpected("Missing draft.");
            }
            ++sent;
            PlayPacketEvent queued = packet(++sequence, PacketDirection::ClientToServer, 0x34);
            queued.injected = true;
            queued.draft_id = id;
            m1tmc::track_draft_send(sends, queued);
            PlayPacketEvent delivered;
            delivered.delivery = m1tmc::PlayPacketDelivery{sequence, true, {}};
            m1tmc::track_draft_send(sends, delivered);
            return sequence;
        };
        return result;
    }
};

void test_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    m1tmc::PacketHistoryEntry entry{
        7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(entry);

    require(repeater.visible && fixture.store.find(1).has_value(), "A pinned packet must create a draft without consulting live history.");

    repeater.key('e');
    repeater.key(21);
    for (auto c : string("0005")) {
        repeater.key(c);
    }
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Editing must update the draft without sending.");

    repeater.key('e');
    repeater.key(21);
    for (auto c : string("0009")) {
        repeater.key(c);
    }
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Invalid known payloads must preserve the valid draft.");
    require(repeater.message.find("validation") != string::npos, "Validation errors must be visible.");

    repeater.key('s');
    repeater.key(27);
    repeater.key('\r');

    require(fixture.sent == 0, "Cancelling send must not send a packet.");
    repeater.key(27);

    repeater.key('s');
    repeater.paste_character('\r');

    require(fixture.sent == 0, "Pasted input must not confirm a send.");

    repeater.key('\r');
    repeater.key('\r');

    require(fixture.sent == 1, "A confirmation must send exactly once.");
    repeater.key(27);

    repeater.key('c');
    auto screen = render_test_page(repeater.render(24, 100), 100, 24);
    string rendered;
    for (const auto& line : screen) {
        rendered += line + '\n';
    }

    require(rendered.find("written to socket") != string::npos && rendered.find("Original:") != string::npos,
        "Repeater must show comparison and correlated delivery status.");

    repeater.key('r');

    require(fixture.store.find(1)->packet.payload[1] == byte{0} && fixture.sent == 1, "Reset must restore the original without sending.");

    repeater.key('e');
    repeater.key(21);
    repeater.paste_character('0');
    repeater.paste_character('0');
    repeater.paste_character('0');
    repeater.paste_character('5');
    repeater.paste_character('\n');

    require(fixture.store.find(1)->packet.payload[1] == byte{0}, "Pasting must not save an edit.");

    repeater.refresh(2);
    require(!repeater.input_active(), "Session changes must cancel pending edits.");
    repeater.key('\r');
    require(fixture.store.find(1)->packet.payload[1] == byte{0}, "Enter after a session change must not apply the cancelled payload.");
    repeater.key(27);

    repeater.key('s');
    repeater.refresh(std::nullopt);
    repeater.key('\r');

    require(fixture.sent == 1, "Session closure must cancel pending sends.");

    repeater.refresh(1);
    repeater.key('x');

    require(!fixture.store.find(1) && fixture.sent == 1, "Deleting a draft must not send.");
    require(m1tmc::parse_draft_hex("-")->empty(), "Empty payload syntax should work.");
    require(!m1tmc::parse_draft_hex("0") && !m1tmc::parse_draft_hex("zz") && !m1tmc::parse_draft_hex(string(131074, '0')),
        "Invalid and oversized hex must be rejected.");

    std::deque<m1tmc::DraftSendStatus> statuses;
    for (std::uint64_t seq = 1; seq <= 65; ++seq) {
        auto event = packet(seq, PacketDirection::ClientToServer, 0x34);
        event.injected = true;
        event.draft_id = 1;
        m1tmc::track_draft_send(statuses, event);
    }

    require(statuses.size() == 64 && statuses.front().sequence == 2, "Delivery tracking must stay bounded.");

    PlayPacketEvent delivery;
    delivery.delivery = m1tmc::PlayPacketDelivery{64, false, "Disconnected"};
    m1tmc::track_draft_send(statuses, delivery);

    require(statuses[62].written == false && !statuses.back().written.has_value(), "Out-of-order completion must update only its own send.");

    delivery.delivery->send_sequence = 1;
    m1tmc::track_draft_send(statuses, delivery);

    require(!statuses.back().written.has_value(), "An evicted completion must not update another send.");
}

void test_repeater_availability_and_neighbor() {
    DraftFixture fixture;
    bool corrupt = false;
    auto access = fixture.access();
    const auto snapshot = access.snapshot;
    access.snapshot = [&](uint64_t session) {
        auto result = snapshot(session);
        if (corrupt && !result.drafts.empty()) {
            result.drafts.front().packet.payload = {byte{0}};
        }
        return result;
    };
    m1tmc::TuiRepeater repeater(access);
    repeater.refresh(1);
    const PacketHistoryEntry source{7, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(source);
    repeater.key('s');
    repeater.refresh(1, false);
    require(!repeater.input_active(), "Losing readiness must cancel a pending send review.");
    repeater.key('s');
    repeater.key('\r');
    require(fixture.sent == 0 && contains_line(repeater.render(30, 120).status, "Send unavailable"), "Unavailable send controls and shortcuts must never transmit.");
    repeater.key(27);
    repeater.refresh(1, true);
    corrupt = true;
    repeater.refresh(1, true);
    const auto invalid = repeater.render(30, 120);
    require(contains_line(invalid.status, "failed validation") && contains_line(invalid.status, "Send unavailable"), "Malformed drafts must reuse engine validation and explain why sending is unavailable.");
    repeater.key('s');
    require(!repeater.input_active() && fixture.sent == 0, "Invalid draft review must not proceed to a send confirmation.");
    corrupt = false;
    repeater.refresh(1, true);
    repeater.create(source);
    repeater.create(source);
    repeater.key('x');
    require(repeater.inspection_draft()->id == 2, "Deleting the final draft must select its nearest neighbor rather than jump to the first draft.");
    const auto page = repeater.render(30, 120);
    require(contains_line(page.status, "Draft #2 | Session #1 | Unchanged") && page.primary_columns < 120 / 2,
        "The selected draft must show its identity and local state while leaving room for editing details.");
}

void test_repeater_send_feedback() {
    DraftFixture fixture;
    auto access = fixture.access();
    const auto send = access.send;
    access.send = [&](uint64_t session, uint64_t id) {
        const auto result = send(session, id);
        fixture.sends.back().written.reset();
        return result;
    };
    m1tmc::TuiRepeater repeater(access);
    repeater.refresh(1);
    repeater.create({7, {772, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});
    repeater.key('s');
    require(fixture.sent == 0, "Requesting a send must still require confirmation.");
    repeater.key('\r');
    auto page = repeater.render(24, 120);
    require(page.message.empty() && contains_line(page.status, "Last send #101: queued"),
        "A queued send must have one authoritative progress display.");
    PlayPacketEvent delivered;
    delivered.delivery = m1tmc::PlayPacketDelivery{101, true, {}};
    m1tmc::track_draft_send(fixture.sends, delivered);
    repeater.refresh(1);
    page = repeater.render(24, 120);
    require(page.message.empty() && contains_line(page.status, "written to socket") && !contains_line(page.status, "queued"),
        "Socket completion must replace queued feedback without implying Minecraft acceptance.");
    repeater.key('s');
    repeater.key('\r');
    page = repeater.render(24, 120);
    require(contains_line(page.status, "Last send #102: queued") && !contains_line(page.status, "written to socket"),
        "The newest send must supersede a prior socket write.");
    delivered.delivery = m1tmc::PlayPacketDelivery{102, false, "Operation cancelled"};
    m1tmc::track_draft_send(fixture.sends, delivered);
    repeater.refresh(1);
    page = repeater.render(24, 120);
    require(page.message.empty() && contains_line(page.status, "failed: Operation cancelled") && page.status_tones.back() == m1tmc::TuiTone::Error,
        "A failed or cancelled write must replace queued feedback and remain visibly unsuccessful.");
}

void test_repeater_reviewed_payload_guards() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});
    repeater.key('s');
    require(fixture.store.edit(1, {byte{0}, byte{5}}).has_value(), "External edit fixture must be valid.");
    repeater.key('\r');
    require(fixture.sent == 0 && !repeater.input_active() && repeater.message.contains("Draft changed"),
        "A changed payload must invalidate its pending send confirmation before the backend is called.");
    repeater.key('e');
    repeater.key(21);
    for (const auto value : string("0003")) {
        repeater.paste_character(value);
    }
    require(fixture.store.edit(1, {byte{0}, byte{2}}).has_value(), "A second external edit fixture must be valid.");
    repeater.key('\r');
    require(fixture.store.find(1)->packet.payload[1] == byte{2} && fixture.sent == 0 && repeater.input_active(),
        "A stale hex editor must not overwrite a newer draft value or send traffic.");
    repeater.key(27);
}

void test_rejected_unchanged_edits() {
    DraftFixture fixture;
    DraftWorkspaceAccess access = fixture.access();
    access.change = [](uint64_t, const DraftCommand&) -> expected<void, string> {
        return unexpected("Fixture rejected the edit.");
    };

    m1tmc::TuiRepeater repeater(access);
    repeater.refresh(1);
    const PacketHistoryEntry original{
        7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    repeater.create(original);
    repeater.key('J');
    repeater.key(19);

    require(repeater.input_active(), "A rejected unchanged document must keep its editor open.");
    require(contains_line(render_test_page(repeater.render(24, 120), 120, 24), "Fixture rejected the edit."),
        "A document rejection must display the backend error.");
    require(
        fixture.store.find(1)->packet.payload == original.packet.payload && fixture.sent == 0, "Rejected documents must preserve the draft and send nothing.");

    repeater.key(27);

    m1tmc::TuiByteInspector inspector;

    require(inspector.open_draft(1, *fixture.store.find(1), access), "The draft byte view must open.");

    inspector.field_mode = false;
    inspector.key('E');
    inspector.key('\r');

    require(inspector.input_active(), "A rejected unchanged byte edit must keep its editor open.");
    require(contains_line(render_test_page(inspector.render(24, 120), 120, 24), "Fixture rejected the edit."),
        "Byte editing must display a backend rejection instead of reporting a save.");
    require(
        fixture.store.find(1)->packet.payload == original.packet.payload && fixture.sent == 0, "Rejected byte edits must preserve the draft and send nothing.");
}

void test_document_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    vector<byte> bytes{byte{8}, byte{1}, byte{44}};
    bytes.insert(bytes.end(), 296, byte{'a'});
    for (const auto c : string("TAIL")) {
        bytes.push_back(static_cast<byte>(c));
    }
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {0x1c, bytes}, false});
    const auto open = [&] {
        repeater.key('J');
    };
    const auto replace = [&](string_view value) {
        repeater.key(21);
        for (const unsigned char character : value) {
            repeater.paste_character(character);
        }
    };
    open();

    require(repeater.input_active(), "Document editing must be active after choosing a path.");

    repeater.escape("\x1b[6~");
    repeater.escape("\x1b[A");
    repeater.escape("\x1b[F");
    string screen;
    for (const auto& line : render_test_page(repeater.render(24, 100), 100, 24)) {
        screen += line + "\n";
    }

    require(screen.contains("TAIL"), "Long values must be fully loaded and reachable with the cursor.");

    repeater.key(19);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == bytes && fixture.sent == 0,
        "Applying an untouched document must preserve bytes and send nothing.");

    open();
    replace("{\n  \"type\": \"string\",\n  \"value\": \"updated\"\n}");
    repeater.paste_character(19);

    require(fixture.store.find(1)->packet.payload == bytes, "Pasted control bytes must not apply a document.");

    repeater.key(19);

    require(!repeater.input_active() &&
            fixture.store.find(1)->packet.payload ==
                vector<byte>{byte{8}, byte{0}, byte{7}, byte{'u'}, byte{'p'}, byte{'d'}, byte{'a'}, byte{'t'}, byte{'e'}, byte{'d'}},
        "Multiline documents must validate and apply locally.");
    require(fixture.sent == 0, "A document apply must never invoke the send action.");

    const auto saved = fixture.store.find(1)->packet.payload;
    open();
    replace("{\"type\":\"byte\",\"value\":128}");
    repeater.key(19);

    require(
        repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Invalid document edits must keep the editor open and preserve the draft.");

    repeater.key(18);
    repeater.key(19);

    require(
        !repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Restoring the original editor value must recover from an invalid edit.");

    open();
    replace("{\"type\":\"string\",\"value\":\"cancelled\"}");
    repeater.key(27);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved, "Escape must cancel without applying.");

    open();

    require(fixture.store.edit_field(1, "reason.value=\"external\"").has_value(), "External edit fixture must succeed.");

    repeater.refresh(1);
    repeater.key(19);

    require(repeater.input_active(), "A stale editor must not overwrite a changed draft.");

    repeater.refresh(2);
    repeater.key(19);

    require(!repeater.input_active() && fixture.sent == 0, "Session changes must cancel document editors.");
}

void test_document_unicode_display() {
    const string content = "{\"text\":\"\xc3\xa9\xf0\x9f\x98\x80\"}";
    vector<byte> bytes{static_cast<byte>(content.size())};
    for (unsigned char character : content) {
        bytes.push_back(static_cast<byte>(character));
    }
    m1tmc::TuiDocumentEditor editor;
    editor.open({1, 7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x2f, bytes}, bytes});

    require(editor.editing, "A single document must open directly without a path prompt.");

    string screen;
    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(screen.contains("é") && screen.contains("😀"), "Unicode values must remain readable as their original UTF-8 text in the terminal.");
    require(editor.apply() == bytes, "Displaying Unicode must not change an untouched document's wire bytes.");
}

void test_document_selection() {
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "playerlist_header");
    const vector<byte> bytes{byte{8}, byte{0}, byte{1}, byte{'h'}, byte{8}, byte{0}, byte{1}, byte{'f'}};
    m1tmc::TuiDocumentEditor editor;
    editor.open({1, 7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {id, bytes}, bytes});

    require(editor.active && !editor.editing, "Multiple whole documents must show a selection list.");

    string screen;
    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(screen.contains("header") && screen.contains("footer") && !screen.contains("Field path:"),
        "Document selection must list actual fields rather than request a typed path.");

    editor.escape("\x1b[B");
    editor.key('\r');

    require(editor.editing, "Choosing a document must open its complete value.");

    editor.key(21);
    for (const auto c : string("{\"type\":\"string\",\"value\":\"new footer\"}")) {
        editor.paste(c);
    }
    const auto result = editor.apply();

    require(result && std::equal(bytes.begin(), bytes.begin() + 4, result->begin()), "Editing one selected document must preserve the other document.");

    const auto footer =
        m1tmc::read_packet_document({id, *result}, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, "footer");

    require(footer && footer->text.contains("new footer"), "The selected footer must be the value that changes.");

    editor.open(
        {2, 8, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{5}}}, {byte{0}, byte{5}}});

    require(editor.editing && editor.apply() == vector<byte>{byte{0}, byte{5}},
        "Packets without NBT or text values must open their decoded fields as editable packet JSON.");

    screen.clear();
    for (const auto& line : render_test_page(editor.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(screen.contains("held_item_slot | c2s | ID 52 | protocol 772") && screen.contains("Packet JSON") && screen.contains("\"slotId\": 5"),
        "The packet JSON editor must identify the packet and show its decoded values.");

    editor.key(27);

    require(!editor.active, "Escape must return from packet JSON without applying anything.");
}

void test_packet_json_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig");
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {id, bytes}, false});
    repeater.key('J');
    string screen;
    for (const auto& line : render_test_page(repeater.render(30, 120), 120, 30)) {
        screen += line;
    }

    require(repeater.input_active() && screen.contains("Packet JSON") && screen.contains("\"x\": 915") && screen.contains("\"y\": 114") &&
            screen.contains("\"z\": 419"),
        "Shift+J must display the reported block_dig packet as a full JSON document.");

    const auto replace = [&](string_view value) {
        repeater.key(21);
        for (const unsigned char character : value) {
            repeater.paste_character(character);
        }
    };
    replace(R"({"status":0,"location":{"x":916,"y":115,"z":420},"face":1,"sequence":300})");
    repeater.paste_character(19);

    require(fixture.store.find(1)->packet.payload == bytes && fixture.sent == 0, "Pasted control bytes must not apply or send packet JSON.");

    repeater.key(19);
    const auto saved = fixture.store.find(1);

    require(saved && !repeater.input_active() && saved->packet.payload != bytes && fixture.sent == 0,
        "Ctrl+S must apply all packet JSON edits to the draft without sending.");

    const auto inspected = m1tmc::describe_packet_structure(m1tmc::decode_packet_structure(saved->packet, saved->context), saved->packet.payload.size());

    require(inspected.contains("location.x: 916") && inspected.contains("location.y: 115") && inspected.contains("location.z: 420") &&
            inspected.contains("sequence: 300"),
        "A saved packet JSON draft must decode to every edited field.");

    repeater.key('J');
    replace(R"({"status":0,"location":{"x":33554432,"y":115,"z":420},"face":1,"sequence":300})");
    repeater.key(19);

    require(repeater.input_active() && fixture.store.find(1)->packet.payload == saved->packet.payload && fixture.sent == 0,
        "Invalid JSON coordinates must leave the editor open and the draft unchanged.");

    repeater.key(18);
    repeater.key(19);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved->packet.payload,
        "Ctrl+R must restore the loaded packet JSON after an invalid edit.");

    repeater.key('J');
    replace("{}");
    repeater.key(27);

    require(!repeater.input_active() && fixture.store.find(1)->packet.payload == saved->packet.payload && fixture.sent == 0,
        "Esc must cancel packet JSON edits without applying or sending.");

    repeater.key('J');

    require(fixture.store.edit_field(1, "face=2").has_value(), "External packet edit fixture must succeed.");

    repeater.refresh(1);
    repeater.key(19);

    require(repeater.input_active() && fixture.store.find(1)->packet.payload != saved->packet.payload && fixture.sent == 0,
        "A stale packet JSON editor must not overwrite an external draft update.");

    repeater.key(27);
    repeater.create({8, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{5}}}, false});
    repeater.key('J');
    replace(R"({"slotId":9})");
    repeater.key(19);

    require(repeater.input_active() && fixture.store.find(2)->packet.payload == vector<byte>{byte{0}, byte{5}},
        "Packet JSON must retain existing semantic validation before updating the draft.");

    repeater.refresh(2);

    require(!repeater.input_active() && fixture.sent == 0, "Session changes must cancel packet JSON editors.");
}

void test_nested_document_repeater() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "window_items");
    const vector<byte> bytes{byte{1}, byte{0}, byte{1}, byte{1}, byte{1}, byte{1}, byte{1}, byte{5}, byte{8}, byte{0}, byte{4}, byte{'t'}, byte{'e'}, byte{'s'},
        byte{'t'}, byte{2}, byte{0}};
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient}, {id, bytes}, false});
    repeater.key('J');
    string screen;
    for (const auto& line : render_test_page(repeater.render(24, 120), 120, 24)) {
        screen += line;
    }

    require(screen.contains("NBT typed JSON") && screen.contains("items[0].anonymous.components[0].data") && screen.contains("test"),
        "Shift+J must automatically load an NBT document nested inside item components.");

    repeater.key(21);
    for (const unsigned char value : string("{\"type\":\"string\",\"value\":\"renamed item\"}")) {
        repeater.paste_character(value);
    }
    repeater.key(19);
    const auto draft = fixture.store.find(1);

    require(draft && !repeater.input_active() && fixture.sent == 0, "A nested document apply must save to the draft without sending.");

    const auto document = m1tmc::read_packet_document(draft->packet, draft->context, "items[0].anonymous.components[0].data");

    require(document && document->text.contains("renamed item"), "The nested item document must contain the applied text.");
}

void test_typed_repeater_edit() {
    DraftFixture fixture;
    m1tmc::TuiRepeater repeater(fixture.access());
    repeater.refresh(1);
    repeater.create({7, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false});
    auto type = [&](string_view expression) {
        repeater.key(27);
        repeater.key('E');
        require(
            contains_line(render_test_page(repeater.render(24, 100), 100, 24), "slotId ="), "Typed editing must offer decoded fields without a manual path.");
        repeater.key('\r');
        repeater.key(21);
        for (const unsigned char character : expression) {
            repeater.key(character);
        }
        repeater.key('\r');
    };
    type("5");

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0, "Typed field editing must save locally without sending.");

    type("9");

    require(fixture.store.find(1)->packet.payload[1] == byte{5} && fixture.sent == 0,
        "Typed field editing must retain existing packet validation and roll back invalid values.");

    repeater.key(27);
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);
    for (unsigned char c : string("2")) {
        repeater.paste_character(c);
    }
    repeater.paste_character('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Pasted newlines must not save typed edits.");

    repeater.key(27);
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Escape must cancel typed edits.");

    repeater.key(27);
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);
    for (unsigned char c : string("1")) {
        repeater.key(c);
    }
    repeater.refresh(2);
    repeater.key('\r');

    require(fixture.store.find(1)->packet.payload[1] == byte{5}, "Session switches must cancel typed edits.");
    repeater.refresh(1);
    repeater.create({8, {47, ProtocolState::Play, PacketDirection::ClientToServer}, {1, {byte{0}}}, false});
    repeater.key('E');
    repeater.key('\r');
    repeater.key(21);
    for (const unsigned char character : string("hello")) {
        repeater.key(character);
    }
    repeater.key('\r');
    require(fixture.store.find(2)->packet.payload == vector<byte>{byte{5}, byte{'h'}, byte{'e'}, byte{'l'}, byte{'l'}, byte{'o'}} && fixture.sent == 0,
        "The field picker must encode plain string input without JSON quotes or sending.");
}

void test_structured_inspection_view() {
    PacketHistory history;
    auto movement = packet(1, PacketDirection::ClientToServer, 0x1d, 25);
    movement.original.payload[0] = byte{0x40};
    movement.original.payload[1] = byte{0x59};
    movement.original.payload[24] = byte{3};
    history.record(movement);
    TuiModel model;
    model.refresh(
        {{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}}, [&history](auto, const auto& filter) { return history.snapshot(filter); });
    string visible;
    for (int page = 0; page < 12; ++page) {
        for (const auto& line : render_test_page(model.render(120, 30), 120, 30)) {
            visible += line + "\n";
        }
        model.scroll_detail(5);
    }

    require(visible.find("fully decoded layout") != string::npos && visible.find("x: 100") != string::npos && visible.find("@0+8") != string::npos,
        "Packet pane must show structured coordinates and byte ranges.");
    require(visible.find("hasHorizontalCollision: true") != string::npos, "Nested flags must remain reachable by detail scrolling.");
}

void test_byte_inspector() {
    using m1tmc::interpret_packet_bytes;
    vector<byte> bytes{byte{0x40}, byte{0x59}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}, byte{0}};

    require(contains_line(interpret_packet_bytes(bytes), "8B double=100"), "Known big-endian double must decode exactly.");

    std::reverse(bytes.begin(), bytes.end());

    require(contains_line(interpret_packet_bytes(bytes, true), "8B double=100"), "Little-endian double must decode exactly.");

    bytes = {byte{0x3f}, byte{0x80}, byte{0}, byte{0}};

    require(contains_line(interpret_packet_bytes(bytes), "4B float=1"), "Known float must decode.");

    bytes.assign(8, byte{0xff});
    auto values = interpret_packet_bytes(bytes);

    require(contains_line(values, "8B integer: unsigned=18446744073709551615 signed=-1"), "Integer interpretation must preserve all 64 bits.");
    require(contains_line(values, "2B integer: unsigned=65535 signed=-1"), "Short signed integers must be sign-extended.");
    require(contains_line(values, "VarInt: invalid"), "Overlong VarInt must be rejected.");

    bytes = {byte{0xac}, byte{0x02}};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: 300 (2B consumed)"), "VarInt must use continuation bits.");
    require(contains_line(interpret_packet_bytes(bytes, true), "VarInt: 300"), "Endian toggle must not change VarInt interpretation.");

    bytes = {byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: -1"), "Minecraft VarInt is signed without ZigZag.");

    bytes.back() = byte{0x10};

    require(contains_line(interpret_packet_bytes(bytes), "VarInt: invalid"), "VarInt overflow bits must be detected.");

    bytes.assign(10, byte{0xff});
    bytes.back() = byte{1};

    require(contains_line(interpret_packet_bytes(bytes), "VarLong: -1"), "VarLong must preserve signed 64-bit values.");

    bytes.back() = byte{2};

    require(contains_line(interpret_packet_bytes(bytes), "VarLong: invalid"), "VarLong overflow bits must be detected.");

    bytes = {byte{0x80}};

    require(contains_line(interpret_packet_bytes(bytes), "incomplete within selection"), "Truncated VarInt must not read outside selection.");
    require(!contains_line(interpret_packet_bytes(bytes), "2B integer"), "Fixed-width interpretations must require enough selected bytes.");
    require(contains_line(interpret_packet_bytes({}), "No bytes selected"), "Empty payloads must work.");

    bytes = {byte{0x1b}, byte{0x0a}, byte{0x41}, byte{0xff}};

    require(contains_line(interpret_packet_bytes(bytes), "ASCII (. = non-printable): ..A."), "ASCII previews must not emit control characters.");

    m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {99, vector<byte>(65536, byte{0})}, false};
    entry.packet.payload.back() = byte{0x41};
    m1tmc::TuiByteInspector inspector;

    require(inspector.open(1, entry, "sequence 9"), "Maximum retained payload must open.");

    entry.packet.payload.back() = byte{0};
    inspector.key('$');
    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.offset == 65535 && contains_line(screen, "selected 1/8"), "End navigation must clamp selection to payload boundary.");
    require(contains_line(screen, "[41]"), "Inspector must own a stable copy through the last payload byte.");

    inspector.key('l');

    require(inspector.offset == 65535, "Navigation must not cross the payload end.");

    inspector.key('0');
    inspector.key('h');

    require(inspector.offset == 0, "Navigation must not underflow.");

    inspector.key(']');

    require(inspector.offset == 256, "Page navigation must reach beyond old preview limit.");

    for (int index = 0; index < 100; ++index) {
        inspector.key('+');
    }

    require(inspector.length == 64, "Byte selection must be bounded.");

    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "ASCII") && contains_line(screen, "VarLong"), "Long selections must retain every interpretation in a small terminal.");

    for (size_t row = 4; row + 2 < screen.size(); ++row) {
        require(screen_width(screen[row]) <= 79, "Hex and interpretations must fit without silently clipping values.");
    }
    for (int index = 0; index < 100; ++index) {
        inspector.key('-');
    }

    require(inspector.length == 1, "Byte selection must remain nonzero.");

    inspector.key('t');

    require(inspector.little_endian, "Endian toggle must work.");

    const auto grid = inspector.render(24, 120);
    render_test_page(grid, 120, 24);
    require(grid.primary.lines.size() >= 2, "The fixture must expose consecutive byte rows.");
    const auto row_bytes = std::stoull(grid.primary.lines[1], nullptr, 16) - std::stoull(grid.primary.lines[0], nullptr, 16);
    const auto before = inspector.offset;
    inspector.key('j');

    require(inspector.offset == before + row_bytes, "Vertical cursor movement must follow rendered row width.");

    entry.packet.payload.clear();
    inspector.open(1, entry, "empty");
    inspector.key('$');
    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "No bytes selected"), "Empty inspection must render and navigate safely.");

    entry.packet.payload.resize(65537);

    require(!inspector.open(1, entry, "oversized"), "Inspector must enforce its snapshot memory limit.");

    inspector.close();

    require(!inspector.visible, "Close must release the snapshot view.");
}

void test_semantic_byte_inspector() {
    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    constexpr auto id = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig");
    const m1tmc::PacketHistoryEntry entry{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {id, bytes}, false};
    m1tmc::TuiByteInspector inspector;

    require(inspector.open(1, entry, "edited draft snapshot"), "A decoded draft snapshot must open in the semantic byte inspector.");
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Fields overlapping selection:"),
        "Byte selection must list actual decoded fields, separate from numeric guesses.");

    inspector.key('f');
    inspector.escape("\x1b[B");
    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.field_mode && inspector.offset == 1 && inspector.length == 4 && contains_line(screen, "location.x = 915"),
        "Selecting X must move the byte selection to X's four covered bytes.");
    require(contains_line(screen, "{c0}") && contains_line(screen, "@4=c0") && contains_line(screen, "@4=[11]000000"),
        "Packed X must show its exact two-bit boundary mask and highlighted bits.");

    inspector.key('t');

    require(inspector.little_endian && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "@4=c0"),
        "Changing candidate endian must not change schema-defined field masks.");

    inspector.key('j');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.offset == 4 && inspector.length == 4 && contains_line(screen, "location.z = 419") && contains_line(screen, "@4=3f") &&
            contains_line(screen, "@7=f0"),
        "Z must highlight both shared boundaries, including bytes shared with X and Y.");
    require(contains_line(screen, "@4=11[000000]") && contains_line(screen, "@7=[0011]0000"),
        "The visual bit groups must show Z's actual six-bit and four-bit ownership.");

    inspector.key('j');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.offset == 7 && inspector.length == 2 && contains_line(screen, "@7=0f") && contains_line(screen, "[72]"),
        "Y must highlight four bits in its first byte and all bits in its second.");

    for (const auto& line : screen) {
        require(screen_width(line) <= 79, "Semantic inspection must fit a minimum-width terminal.");
    }
    inspector.escape("\x1b[F");

    require(inspector.offset == 10 && inspector.length == 1, "End in field mode must select the final field.");

    inspector.escape("\x1b[H");
    inspector.key('k');

    require(inspector.offset == 0 && inspector.length == 1, "Field navigation must clamp at the first field.");

    inspector.escape("\x1b[6~");

    require(inspector.offset == 10, "Field page navigation must clamp at the last field.");

    inspector.key('f');
    inspector.key('0');
    for (int index = 0; index < 4; ++index) {
        inspector.key('l');
    }
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(!inspector.field_mode && inspector.offset == 4 && contains_line(screen, "Fields overlapping selection: 2") &&
            contains_line(screen, "location.x = 915") && contains_line(screen, "location.z = 419"),
        "Selecting a shared byte must show both X and Z.");

    inspector.key('n');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.z"),
        "Overlap navigation must expose another field without moving the bytes.");

    inspector.key('p');
    inspector.key('f');

    require(inspector.field_mode && inspector.offset == 1 && inspector.length == 4, "The chosen byte overlap must become the field selected by f.");

    inspector.key('i');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "Candidate interpretations") && contains_line(screen, "VarInt:"), "Numeric candidates must remain available explicitly.");

    inspector.key('i');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.x"),
        "Leaving candidate interpretations must restore the semantic field panel.");

    inspector.key('+');

    require(!inspector.field_mode && inspector.length == 5, "Changing byte selection length must leave field mode.");
    require(entry.packet.payload == bytes, "Semantic inspection and navigation must never edit the packet snapshot.");

    inspector.open(1, {10, entry.context, {32767, bytes}, false}, "unknown");
    inspector.key('f');

    require(!inspector.field_mode && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "No decoded field") &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Layout: unknown"),
        "Unknown packets must retain raw byte inspection without fabricated semantic fields.");

    inspector.open(1, {11, entry.context, {id, {byte{0}, byte{1}}}, false}, "malformed");
    inspector.key('$');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "Layout: malformed") && contains_line(screen, "No decoded field"),
        "Undecoded suffix bytes must not inherit fields from a malformed prefix.");

    inspector.close();

    require(!inspector.visible && !inspector.field_mode, "Closing the view must clear semantic selection state.");
}

void test_draft_byte_inspector() {
    DraftFixture fixture;
    const m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {0x34, {byte{0}, byte{0}}}, false};
    const auto id = fixture.store.create(entry);

    require(id.has_value(), "A held-slot draft must be available for byte editing.");

    m1tmc::TuiByteInspector inspector;
    inspector.open(1, entry, "live snapshot");
    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Read-only snapshot"),
        "Live byte inspection must require a draft before editing.");

    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('f');
    inspector.key('E');
    inspector.escape("\x1b[H");
    for (int index = 0; index < 3; ++index) {
        inspector.escape("\x1b[C");
    }
    inspector.escape("\x1b[3~");
    inspector.key('5');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Hex: 0005|"), "Selected hex must support cursor movement and Delete.");

    inspector.key(18);

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Hex: 0000|"), "Ctrl+R must restore the selection without changing the draft.");

    inspector.key(21);
    for (const auto value : string("00 05\r\n")) {
        inspector.paste_character(value);
    }
    inspector.paste_character(19);
    inspector.paste_character(4);

    require(inspector.input_active() && fixture.store.find(*id)->packet.payload == entry.packet.payload && fixture.sent == 0,
        "Pasted newlines and control keys must neither save nor send.");

    inspector.key('\r');
    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(!inspector.input_active() && fixture.store.find(*id)->packet.payload == vector<byte>{byte{0}, byte{5}} && contains_line(screen, "slotId = 5"),
        "Saving selected hex must refresh the actual decoded field value.");
    require(fixture.store.find(*id)->original_payload == entry.packet.payload && fixture.sent == 0, "Byte editing must preserve the original and never send.");

    inspector.key('c');
    screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(contains_line(screen, "O ") && contains_line(screen, "| E ") && contains_line(screen, "*[05]") && contains_line(screen, "1 changed"),
        "Comparison must display original and edited bytes with differing offsets marked.");

    for (const auto& line : screen) {
        require(screen_width(line) <= 79, "Original and edited byte columns must fit an 80-column terminal.");
    }
    inspector.key('E');
    inspector.key(21);
    for (const auto value : string("0009")) {
        inspector.key(value);
    }
    inspector.key(19);

    require(inspector.input_active() && fixture.store.find(*id)->packet.payload.back() == byte{5} &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Known packet payload failed validation"),
        "Rejected known-packet bytes must leave the edit open and preserve the draft.");

    inspector.key(27);

    require(!inspector.input_active() && inspector.visible, "Esc must cancel selected-byte input without closing inspection.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('0');
    inspector.key('\r');

    require(inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "complete hexadecimal byte pairs"),
        "Odd hex input must be rejected without saving.");
    require(fixture.store.edit(*id, {byte{0}, byte{6}}).has_value(), "An external draft edit must succeed in the fixture.");

    inspector.key(21);
    for (const auto value : string("0007")) {
        inspector.key(value);
    }
    inspector.key('\r');

    require(fixture.store.find(*id)->packet.payload.back() == byte{6} && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft changed"),
        "A stale byte editor must not overwrite an external draft edit.");

    inspector.close();
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('E');

    require(fixture.store.erase(*id), "The fixture draft must be deleted.");

    inspector.key('\r');

    require(inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft deleted or session closed"),
        "A deleted draft must reject saving and retain the pending text until cancellation.");

    inspector.close();

    require(!inspector.visible && !inspector.input_active() && fixture.sent == 0, "Closing byte inspection must discard input and never send.");
}

void test_packed_byte_edits() {
    DraftFixture fixture;
    const vector<byte> bytes{byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
    const m1tmc::PacketHistoryEntry entry{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {40, bytes}, false};
    const auto id = fixture.store.create(entry);

    require(id.has_value(), "Packed-coordinate draft must be created.");

    m1tmc::TuiByteInspector inspector;
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('f');
    inspector.key('j');
    inspector.key('E');
    inspector.key(21);
    for (const auto value : string("ffffffff")) {
        inspector.key(value);
    }
    inspector.key('\r');
    auto edited = fixture.store.find(*id)->packet.payload;

    require(edited[1] == byte{0xff} && edited[2] == byte{0xff} && edited[3] == byte{0xff} && edited[4] == byte{0xc0} && edited[7] == byte{0x30} &&
            edited[8] == byte{0x72},
        "Packed X replacement must merge its mask and preserve both neighboring coordinates.");
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: -1"), "Packed field values must decode after byte edits.");

    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 419"), "Editing X must preserve Z.");

    inspector.key('j');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 114"), "Editing X must preserve Y.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('0');
    inspector.key('0');
    inspector.key('\r');

    require(inspector.input_active() && fixture.store.find(*id)->packet.payload == edited &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Packed fields keep their byte width"),
        "Packed replacement must reject a different byte width.");

    inspector.key(27);
    inspector.key('0');
    inspector.key('E');
    inspector.key(21);
    for (const auto value : string("ac02")) {
        inspector.key(value);
    }
    inspector.key('\r');

    require(!inspector.input_active() && inspector.offset == 0 && inspector.length == 2 && fixture.store.find(*id)->packet.payload.size() == 12,
        "A field VarInt replacement may grow and must update its selection.");

    inspector.key('j');

    require(inspector.offset == 2 && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Field: location.x") &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "@2+4"),
        "Variable-length prefix edits must remap all subsequent field offsets.");

    inspector.key('$');
    inspector.key('E');
    inspector.key(21);
    for (const auto value : string("ac02")) {
        inspector.key(value);
    }
    inspector.key(19);

    require(!inspector.input_active() && inspector.offset == 11 && inspector.length == 2 &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Value: 300"),
        "A trailing VarInt edit must grow without using stale ranges.");

    inspector.key('c');

    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "*--"), "Comparison must show positions added beyond the original payload.");

    inspector.key('E');
    inspector.key(21);
    inspector.key('8');
    inspector.key('0');
    inspector.key('\r');

    require(inspector.input_active() && fixture.store.find(*id)->packet.payload.size() == 13 &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Edit changes the field layout"),
        "Malformed field encodings must be rejected before changing a draft.");
    require(entry.packet.payload == bytes && fixture.store.find(*id)->original_payload == bytes && fixture.sent == 0,
        "Packed and variable-length editing must preserve snapshots and original bytes without sending.");
}

void test_direct_hex_grid() {
    for (const size_t columns : {80, 120, 160}) {
        DraftFixture fixture;
        PacketHistoryEntry source{9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer},
            {32767, vector<byte>(96, byte{0x41})}, false};
        const auto id = *fixture.store.create(source);
        m1tmc::TuiByteInspector inspector;
        inspector.open_draft(1, *fixture.store.find(id), fixture.access());
        inspector.offset = 48;
        inspector.key('e');
        auto page = inspector.render(30, columns);
        require(page.prompt.empty() && page.primary.caret.has_value(), "Direct editing must place a cursor in the grid without a payload text prompt.");
        m1tmc::TuiPageAreas areas;
        m1tmc::render_tui_page(page, columns, 30, &areas);
        const auto first_line = page.primary.lines.front().substr(0, 8);
        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(page.primary.caret->column), areas.primary.box.y_min),
            "Mouse editing must allow selecting a different visible row.");
        require(inspector.render(30, columns).primary.lines.front().substr(0, 8) == first_line, "Clicking a visible middle row must not scroll the grid.");
        inspector.offset = 48;
        page = inspector.render(30, columns);
        m1tmc::render_tui_page(page, columns, 30, &areas);
        require(inspector.select_at(page, areas, areas.primary.box.x_min + static_cast<int>(page.primary.caret->column) + 1,
            areas.primary.box.y_min + static_cast<int>(page.primary.caret->row)), "Mouse positioning must work while editing a grid.");
        inspector.key('2');
        require(contains_line(inspector.render(30, columns).primary.lines, "42") && inspector.offset == 49,
            "Clicking a low nibble must preserve the high nibble and advance to the next byte.");
        require(inspector.render(30, columns).primary.lines.front().substr(0, 8) == first_line, "Selecting a visible grid byte must preserve its viewport.");
        const auto before_scroll = inspector.offset;
        require(inspector.scroll_bytes(-1) && inspector.offset == before_scroll, "Wheel scrolling must preserve the byte cursor.");
        inspector.render(30, columns);
        inspector.escape("\x1b[C");
        require(inspector.render(30, columns).primary.caret.has_value(), "Keyboard navigation must reveal the cursor after manual scrolling.");
        inspector.key(27);
        inspector.offset = 48;
        inspector.key('e');
        inspector.key('5');
        inspector.key('a');
        page = inspector.render(30, columns);
        require(contains_line(render_test_page(page, columns, 30), "UNSAVED local bytes") &&
            contains_line(page.primary.lines, "5a") && contains_line(page.primary.lines, "Z"), "Hex and ASCII must immediately display the same unsaved byte.");
        require(fixture.store.find(id)->packet.payload == source.packet.payload, "Typing must not update the draft before local Apply.");
        inspector.escape("\x1b[D");
        inspector.key('b');
        inspector.key(19);
        auto expected = source.packet.payload;
        expected[48] = byte{0x5b};
        require(fixture.store.find(id)->packet.payload == expected && fixture.sent == 0, "Nibble edits must preserve the neighboring nibble and every unrelated byte.");
        inspector.key('e');
        inspector.offset = 20;
        inspector.length = 2;
        for (const auto value : string("123")) {
            inspector.paste_character(value);
        }
        inspector.finish_paste();
        inspector.key(19);
        require(inspector.input_active() && fixture.store.find(id)->packet.payload == expected, "Odd hex paste must be atomic and must block Apply until corrected.");
        inspector.key(21);
        for (const auto value : string("00 zz")) {
            inspector.paste_character(value);
        }
        inspector.finish_paste();
        require(contains_line(render_test_page(inspector.render(30, columns), columns, 30), "Paste rejected"), "Malformed paste must remain visible and recoverable.");
        inspector.key(21);
        for (const auto value : string("00 ff")) {
            inspector.paste_character(value);
        }
        inspector.finish_paste();
        inspector.key(19);
        expected[20] = byte{0};
        expected[21] = byte{0xff};
        require(fixture.store.find(id)->packet.payload == expected, "A range paste must replace exactly the selected bytes.");
        inspector.key('e');
        inspector.escape("\x1b[2~");
        inspector.key('c');
        inspector.key('d');
        inspector.key(19);
        expected.insert(expected.begin() + 22, byte{0xcd});
        require(fixture.store.find(id)->packet.payload == expected, "Insert must add a complete byte only when explicitly enabled.");
        inspector.offset = 22;
        inspector.key('e');
        inspector.escape("\x1b[3~");
        inspector.key(19);
        expected.erase(expected.begin() + 22);
        require(fixture.store.find(id)->packet.payload == expected, "Delete must remove the selected byte without changing its neighbors.");
        inspector.key('e');
        inspector.key('0');
        inspector.key(18);
        inspector.key(27);
        require(fixture.store.find(id)->packet.payload == expected && fixture.sent == 0, "Undo and Cancel must preserve the saved draft without sending.");
        inspector.key('e');
        require(fixture.store.reset(id).has_value(), "The external reset fixture must succeed.");
        inspector.refresh();
        require(!inspector.visible && !inspector.input_active(), "An external reset must discard a stale grid edit.");
        source.packet.payload.clear();
        const auto empty_id = *fixture.store.create(source);
        inspector.open_draft(1, *fixture.store.find(empty_id), fixture.access());
        inspector.key('e');
        inspector.key('f');
        inspector.key('f');
        require(contains_line(render_test_page(inspector.render(30, columns), columns, 30), "End of payload"), "Overwrite must never grow even an empty payload.");
        inspector.escape("\x1b[2~");
        inspector.key('f');
        inspector.key('f');
        inspector.key(19);
        require(fixture.store.find(empty_id)->packet.payload == vector<byte>{byte{0xff}}, "Explicit insertion must support empty payloads.");
    }
}

void test_raw_byte_edits() {
    DraftFixture fixture;
    const m1tmc::PacketHistoryEntry entry{
        9, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer}, {32767, {byte{1}, byte{2}, byte{3}}}, false};
    const auto id = fixture.store.create(entry);

    require(id.has_value(), "Opaque packets must support raw drafts.");

    m1tmc::TuiByteInspector inspector;
    inspector.open_draft(1, *fixture.store.find(*id), fixture.access());
    inspector.key('E');
    inspector.key(21);
    inspector.key('\r');

    require(!inspector.input_active() && fixture.store.find(*id)->packet.payload.empty(), "Clearing selected raw bytes must support an empty opaque payload.");

    inspector.key('c');
    inspector.key('$');
    auto screen = render_test_page(inspector.render(24, 80), 80, 24);

    require(inspector.offset == 2 && contains_line(screen, "* -- ") && contains_line(screen, "3 changed"),
        "Removed trailing bytes must remain navigable in original/edited comparison.");

    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Removed bytes have no editable range"),
        "A removed original position must not be reused as an invalid edited offset.");

    inspector.key('0');
    inspector.key('E');
    inspector.key('f');
    inspector.key('f');
    inspector.key('\r');

    require(fixture.store.find(*id)->packet.payload == vector<byte>{byte{0xff}}, "Empty raw drafts must allow insertion of selected bytes.");
    require(contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Layout: unknown"), "Opaque edits must not claim semantic decoding.");

    auto unavailable = fixture.access();
    unavailable.snapshot = [](auto) {
        return m1tmc::DraftWorkspaceSnapshot{};
    };
    inspector.open_draft(2, *fixture.store.find(*id), unavailable);
    inspector.key('E');

    require(!inspector.input_active() && contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Draft deleted or session closed"),
        "A closed session must not open a selected-byte editor.");

    auto large = entry;
    large.packet.payload.assign(65536, byte{0});
    const auto large_id = fixture.store.create(large);

    require(large_id.has_value(), "The largest supported draft must be created.");

    inspector.open_draft(1, *fixture.store.find(*large_id), fixture.access());
    inspector.length = 1;
    inspector.key('E');
    inspector.key(21);
    for (const auto value : string("0001")) {
        inspector.key(value);
    }
    inspector.key('\r');

    require(inspector.input_active() && fixture.store.find(*large_id)->packet.payload.size() == 65536 &&
            contains_line(render_test_page(inspector.render(24, 80), 80, 24), "Edited draft exceeds 64 KiB"),
        "A selected-byte splice must enforce the total draft size limit before saving.");
    require(fixture.sent == 0, "Raw, missing-session and size-limit paths must never send.");
}

struct InterceptFixture {
    m1tmc::PacketInterception queue;

    m1tmc::InterceptionWorkspaceAccess access() {
        return {[this](auto) {
                    m1tmc::InterceptionSnapshot snapshot;
                    snapshot.ready = true;
                    snapshot.armed = queue.armed();
                    snapshot.direction = queue.direction();
                    snapshot.identifier = queue.identifier();
                    snapshot.held = queue.head();
                    snapshot.edited = queue.edited();
                    snapshot.edit_revision = queue.revision();
                    snapshot.frames = queue.queued_frames();
                    snapshot.bytes = queue.queued_bytes();
                    snapshot.maximum_frames = queue.frame_limit();
                    snapshot.maximum_bytes = queue.byte_limit();
                    snapshot.remaining_ms = 29000;
                    return snapshot;
                },
            [this](auto number, const m1tmc::InterceptionCommand& command) {
                if (command.action == m1tmc::InterceptionAction::Arm) {
                    require(queue.arm(command.direction, command.identifier, std::chrono::milliseconds(command.timeout_ms)).has_value(),
                        "Terminal fixture must arm.");

                    queue.offer({command.identifier, {byte{0}, byte{7}}}, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, command.direction}, 77,
                        {byte{1}}, m1tmc::PacketInterception::Clock::now());
                    return string("Fixture held sequence 77.");
                }

                require(command.sequence == 77, "Terminal action must use the fixture held sequence.");

                if (command.action == m1tmc::InterceptionAction::Edit || command.action == m1tmc::InterceptionAction::EditField ||
                    command.action == m1tmc::InterceptionAction::Reset) {
                    const auto result = command.action == m1tmc::InterceptionAction::Edit ? queue.edit(77, command.payload)
                        : command.action == m1tmc::InterceptionAction::EditField          ? queue.edit_field(77, command.expression)
                                                                                          : queue.reset(77);
                    return result ? string("Fixture edit saved locally.") : result.error();
                }
                const string action = command.action == m1tmc::InterceptionAction::Drop ? "drop" : queue.edited() ? "forward edited" : "forward";
                const auto output = command.action == m1tmc::InterceptionAction::Forward ? queue.forward(77, std::nullopt)
                                                                                         : queue.release(77, command.action == m1tmc::InterceptionAction::Drop);
                require(output.has_value(), "Terminal fixture release must succeed.");

                return "Fixture " + action + " session " + std::to_string(number) + " sequence 77.";
            }};
    }
};

void run_terminal_fixture(bool disconnect, bool packet_json, bool mutations, bool byte_preview = false) {
    boost::asio::io_context context;
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    history.record(packet(2, PacketDirection::ServerToClient, 0x0a));
    auto document = packet(3, PacketDirection::ServerToClient, 0x1c);
    document.original.payload = {byte{8}, byte{0}, byte{6}, byte{'b'}, byte{'e'}, byte{'f'}, byte{'o'}, byte{'r'}, byte{'e'}};
    history.record(document);
    if (byte_preview) {
        auto raw = packet(4, PacketDirection::ClientToServer, 32767);
        raw.original.payload.clear();
        for (size_t index = 0; index < 64; ++index) {
            raw.original.payload.push_back(static_cast<byte>(index % 26 + 'A'));
        }
        history.record(raw);
    }
    if (packet_json) {
        auto digging = packet(
            4, PacketDirection::ClientToServer, m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig"));
        digging.original.payload = {byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
        history.record(digging);
    }
    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}, {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    unsigned int total_sends = 0;
    const m1tmc::test::TerminalRestoreCheck terminal;

    boost::asio::signal_set signals(context, SIGINT, SIGTERM);
    signals.async_wait([&context](const auto& error, int) {
        if (!error) {
            context.stop();
        }
    });
    boost::asio::steady_timer closing(context);
    if (disconnect) {
        closing.expires_after(std::chrono::seconds(1));
        closing.async_wait([&sessions](const auto& error) {
            if (!error) {
                sessions.clear();
            }
        });
    }
    {
        DraftFixture drafts;
        InterceptFixture interception;
        m1tmc::MutationWorkspace workspace;
        m1tmc::ScriptWorkspaceAccess scripts;
        if (mutations) {
            scripts.directory = m1tmc::default_script_directory();
        }
        TerminalUi ui(
            context, [&sessions] { return sessions; }, [&history](auto, const auto& filter) { return history.snapshot(filter); }, drafts.access(), {},
            interception.access(), scripts);
        if (mutations) {
            ui.set_mutation_workspace({[&](auto, auto draft, const auto& specification) { return workspace.generate(drafts.store, draft, specification); },
                                          [&](auto, std::string_view batch, auto index) { return workspace.stage(drafts.store, batch, index); }},
                scripts.directory);
        }
        for (int index = 0; index < 100; ++index) {
            std::cout << "Fixture log " << index << '\n';
        }
        std::cout << "Remote log: \x1b[31m control sequence\n";
        ui.start();
        context.run();
        total_sends = drafts.sent;
        if (mutations) {
            require(drafts.sent == 0, "Mutation preview fixture must not send packets.");
        }
    }

    terminal.verify();

    std::cout << "Draft sends: " << total_sends << '\n';
    std::cout << (mutations ? "Mutation terminal restored. No sends.\n" : "Terminal restored.\n");
}

}

void test_script_page_navigation() {
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-script-pages-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    for (int index = 100; index < 125; ++index) {
        std::ofstream file(directory / ("script-" + std::to_string(index) + ".m1t"));
        file << "protocol 772\n";
    }
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    m1tmc::TuiScripts scripts(access);
    scripts.open(1);
    scripts.escape("\x1b[6~");
    scripts.key('\r');

    require(
        contains_line(render_test_page(scripts.render(24, 120), 120, 24), "script-110.m1t"), "PgDn must move by a page of saved scripts rather than one row.");

    scripts.key('f');
    scripts.escape("\x1b[5~");
    scripts.key('\r');

    require(contains_line(render_test_page(scripts.render(24, 120), 120, 24), "script-100.m1t"), "PgUp must return by the same page size.");

    std::filesystem::remove_all(directory);
}

void test_script_editing_and_run_feedback() {
    const auto directory = m1tmc::test::temporary_directory("m1tmc-script-edit-");
    m1tmc::ExperimentSnapshot run;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    access.snapshot = [&] {
        return run;
    };
    string submitted;
    access.run = [&](auto, std::string_view source) {
        submitted = source;
        ++run.run_id;
        run.phase = m1tmc::ExperimentPhase::Running;
        return string("Submitted");
    };
    m1tmc::TuiScripts scripts(access);
    scripts.open(7);
    scripts.key('n');
    for (const unsigned char value : string("protocol 772\n  wait 1")) {
        scripts.paste(value);
    }
    scripts.key('\r');
    for (const unsigned char value : string("wait 2")) {
        scripts.paste(value);
    }
    for (const unsigned char value : string("\nshow-any number 1")) {
        scripts.paste(value);
    }
    const string expected = "protocol 772\n  wait 1\n  wait 2\nshow-any number 1";
    scripts.key(19);
    for (const unsigned char value : string("indented")) {
        scripts.paste(value);
    }
    scripts.key('\r');
    const auto file = directory / "indented.m1t";
    auto read = [&](const auto& path) {
        std::ifstream input(path);
        return string(std::istreambuf_iterator<char>(input), {});
    };
    require(read(file) == expected && scripts.render(24, 120).primary.caret, "Saving must retain editor focus and exact typed/pasted indentation.");
    scripts.key(5);
    scripts.key('r');
    require(submitted == expected && contains_line(scripts.render(24, 120).status, "Runner: Running"), "Run must submit the exact saved buffer and expose engine state.");
    run.phase = m1tmc::ExperimentPhase::AwaitingPacket;
    require(contains_line(scripts.render(24, 120).status, "Waiting for packet"), "Packet waits must remain distinct from execution.");
    run.phase = m1tmc::ExperimentPhase::AwaitingReplacement;
    require(contains_line(scripts.render(24, 120).status, "Interception armed"), "Replacement arming must use the actual runner phase.");
    run.phase = m1tmc::ExperimentPhase::Completed;
    run.queued = 1;
    require(contains_line(scripts.render(24, 120).status, "acceptance unknown"), "Completed steps must not imply socket writes or Minecraft acceptance.");
    run.phase = m1tmc::ExperimentPhase::Failed;
    run.failure_source_line = 2;
    run.message = "helpers.js:8: test error";
    for (const size_t width : {80, 120, 160}) {
        const auto page = scripts.render(40, width);
        require(contains_line(page.status, "Submitted run error at line 2"), "Failure feedback must identify the submitted source line.");
        require(contains_line(page.secondary.lines, "helpers.js:8"), "Detailed runtime errors must remain visible outside the trace log.");
    }
    scripts.key('e');
    scripts.paste(' ');
    scripts.key(18);
    require(scripts.render(24, 120).prompt.contains("Discard"), "Restore must confirm before discarding modifications.");
    scripts.cancel_input();
    require(scripts.render(24, 120).primary.caret.has_value(), "Cancelling restore must keep editor focus and content.");
    scripts.key(18);
    scripts.key('y');
    scripts.key(5);
    std::ofstream(file) << "external update";
    scripts.key('s');
    scripts.key('\r');
    require(read(file) == "external update" && scripts.render(24, 120).message.contains("changed externally"), "Save must not overwrite externally modified content.");
    scripts.key(21);
    for (const unsigned char value : string("copy")) {
        scripts.paste(value);
    }
    scripts.key('\r');
    require(read(directory / "copy.m1t") == expected, "Save under a new name must preserve the reviewed buffer after a conflict.");
    scripts.key('n');
    for (unsigned line = 0; line < 20; ++line) {
        for (const unsigned char value : string("# row\n")) {
            scripts.paste(value);
        }
    }
    require(scripts.place_cursor(0, 0), "A new editor must accept cursor positioning.");
    scripts.escape("\x1b[6~");
    require(contains_line(scripts.render(24, 80).status, "line 11, column 1"), "Page Down must move through the editable buffer.");
    scripts.escape("\x1b[5~");
    require(contains_line(scripts.render(24, 80).status, "line 1, column 1"), "Page Up must preserve the editing column.");
    std::filesystem::remove_all(directory);
}

void test_script_workspace() {
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-script-ui-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    unsigned runs = 0;
    unsigned checks = 0;
    unsigned stops = 0;
    std::string executed;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    access.check = [&](std::string_view source) {
        ++checks;
        return source.empty() ? "Empty" : "Valid";
    };
    access.run = [&](auto session, std::string_view source) {
        const auto parsed = m1tmc::parse_experiment_script(source);
        require(session == (parsed && !m1tmc::experiment_requires_session(*parsed) ? 0 : 7),
            "TUI network runs must retain the selected connection; local calculations must use no session.");

        ++runs;
        executed = source;
        return "Started";
    };
    access.stop = [&] {
        ++stops;
        return "Stopped";
    };
    access.status = [] {
        return "idle";
    };
    access.trace = [] {
        return std::vector<std::string>{"Script line 1: test trace"};
    };
    {
        m1tmc::TuiScripts scripts(access);
        scripts.open(7);
        scripts.key('n');
        for (const auto value : std::string("send c2s 0x34 0000\n")) {
            scripts.paste(value);
        }
        scripts.key(5);
        scripts.key('v');

        require(checks == 1 && runs == 0, "Validation must not run scripts.");

        scripts.key('r');

        require(runs == 0, "Unsaved scripts must not run.");

        scripts.key(19);
        for (const auto value : std::string("example")) {
            scripts.paste(value);
        }
        scripts.key('\r');

        require(std::filesystem::is_regular_file(directory / "example.m1t"), "Save must persist the script.");

        scripts.key('r');

        require(runs == 1 && executed == "send c2s 0x34 0000\n", "Run must use exactly the visible saved buffer.");

        scripts.key('e');
        scripts.escape("\x1b[H");
        scripts.paste(' ');
        scripts.close();

        require(stops == 0, "Leaving scripts must not stop an active run.");

        scripts.open(7);
        scripts.key('r');

        require(runs == 1, "Dirty state must survive leaving the workspace.");

        scripts.key('d');
        scripts.key('y');
        scripts.key('r');

        require(runs == 2, "Discard must restore the saved buffer.");

        scripts.key('x');

        require(stops == 1, "Stop must call the runner explicitly.");

        scripts.key('t');
        const auto screen = render_test_page(scripts.render(24, 120), 120, 24);

        require(std::any_of(screen.begin(), screen.end(), [](const auto& line) { return line.find("test trace") != std::string::npos; }),
            "Trace view must show execution messages.");
    }
    {
        m1tmc::TuiScripts reopened(access);
        reopened.open(7);
        reopened.key('\r');
        reopened.key('r');

        require(runs == 3, "Saved scripts must reload in a new workspace.");

        std::ofstream external(directory / "example.m1t");
        external << "invalid externally changed file";
        external.close();
        reopened.key('r');

        require(runs == 4 && executed == "send c2s 0x34 0000\n", "External edits must not silently change the visible run snapshot.");

        reopened.key('s');
        reopened.key(21);
        for (const auto value : std::string("../escape")) {
            reopened.paste(value);
        }
        reopened.key('\r');
        const auto screen = render_test_page(reopened.render(24, 120), 120, 24);

        require(std::any_of(screen.begin(), screen.end(), [](const auto& line) { return line.find("Name: 1..64") != std::string::npos; }),
            "Save must reject path traversal.");

        reopened.close();
        reopened.open(std::nullopt);
        reopened.key('r');

        require(runs == 4, "Network scripts still require an active connection.");
    }
    {
        m1tmc::TuiScripts scripts(access);
        scripts.open(std::nullopt);
        scripts.key('n');
        for (const auto value : std::string("protocol 769\nshow-any number 42\n")) {
            scripts.paste(value);
        }
        scripts.key(5);
        scripts.key('s');
        for (const auto value : std::string("local")) {
            scripts.paste(value);
        }
        scripts.key('\r');
        const auto page = scripts.render(24, 80);
        require(page.title.contains("local") &&
                std::any_of(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.key == 'r' && action.enabled; }),
            "A saved native calculation must offer Run without a Minecraft connection.");
        scripts.key('r');
        require(runs == 5 && executed == "protocol 769\nshow-any number 42\n",
            "TUI local execution must submit the exact reviewed source without a fabricated session.");
    }
    {
        m1tmc::TuiScripts scripts(access);
        scripts.open(7);
        scripts.key('n');
        for (unsigned index = 0; index < 300; ++index) {
            scripts.paste('a');
        }
        scripts.escape("\x1b[H");
        scripts.escape("\x1b[3~");
        scripts.paste('b');
        scripts.escape("\x1b[F");
        const auto page = scripts.render(24, 80);

        require(page.primary.caret && page.primary.caret->column < 80 && page.primary.first_column > 0 && !page.primary.lines.front().starts_with("..."),
            "Long-line editing must keep a terminal caret visible without adding copyable markers.");

        scripts.key(19);
        for (const auto value : std::string("example")) {
            scripts.paste(value);
        }
        scripts.key('\r');
        std::ifstream original(directory / "example.m1t");
        std::string contents;
        std::getline(original, contents);

        require(contents == "invalid externally changed file", "Save-as must not overwrite an existing named script.");
    }
    std::filesystem::remove_all(directory);
}

int main(int count, char** arguments) {
    if (count == 2) {
        run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect", string_view(arguments[1]) == "--terminal-packet-json",
            string_view(arguments[1]) == "--terminal-mutations", string_view(arguments[1]) == "--terminal-bytes");
    } else {
        test_script_editing_and_run_feedback();
        test_script_workspace();
        test_script_page_navigation();
        test_model();
    test_live_snapshot_retention();
    test_packet_empty_states();
        test_repeater();
    test_repeater_send_feedback();
    test_repeater_availability_and_neighbor();
    test_repeater_reviewed_payload_guards();
        test_analysis_filters_and_bookmarks();
        test_packet_status_and_pane_layout();
        test_log_filters_and_concurrent_retention();
        test_operational_status_ownership();
        test_log_view();
        test_log_selection_and_severity();
        test_exclusions();
        test_packet_type_views();
        test_byte_inspector();
        test_semantic_byte_inspector();
        test_draft_byte_inspector();
        test_packed_byte_edits();
        test_direct_hex_grid();
        test_raw_byte_edits();
        test_structured_inspection_view();
        test_typed_repeater_edit();
        test_rejected_unchanged_edits();
        test_document_repeater();
        test_document_unicode_display();
        test_document_selection();
        test_packet_json_repeater();
        test_nested_document_repeater();
    }
}
