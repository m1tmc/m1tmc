// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspaceTestSupport.hpp"
#include "ui/TuiModel.hpp"
#include "ui/workspaces/TuiScripts.hpp"

namespace m1tmc::test::tui {

using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_width;

using m1tmc::PacketDirection;
using m1tmc::PacketHistory;
using m1tmc::PacketHistoryFilter;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::terminal_text;
using m1tmc::TuiModel;
using m1tmc::TuiPacketView;
using std::byte;
using std::string;
using std::uint64_t;
using std::vector;

void test_model() {
    PacketHistory history;
    history.record(packet(1, PacketDirection::ClientToServer, 0x34));
    history.record(packet(2, PacketDirection::ClientToServer, 0x34));

    auto read = [&history](auto, const auto& filter) {
        return history.snapshot(filter);
    };
    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true},
        {2, ProtocolState::Login, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, false, false}
    };
    TuiModel model;
    model.refresh(sessions, read);

    require(model.session == 1 && model.history.entries.front().sequence == 2, "The only ready Play connection should be selected automatically.");

    model.move_selection(1);
    history.record(packet(3, PacketDirection::ClientToServer, 0x34));
    model.refresh(sessions, read);

    require(
        model.paused &&
        model.render(120, 30).primary.paused &&
        model.history.entries[model.selected].sequence == 1,
        "Navigation must freeze the view while traffic continues."
    );

    model.move_selection(9999);

    require(model.selected == 1, "Selection must stop at the last displayed row.");

    model.move_selection(-9999);

    require(model.selected == 0, "Selection must stop at the first displayed row.");

    model.toggle_pause();
    model.refresh(sessions, read);

    require(
        !model.paused &&
        !model.render(120, 30).primary.paused &&
        model.history.entries.front().sequence == 3,
        "Resuming should follow the latest packet."
    );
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

    require(
        model.session == 2 &&
        !model.paused &&
        model.history.entries.empty(),
        "Changing sessions must discard the old view."
    );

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

    require(!model.session && contains_line(model.connection_status(), "Choose a connection"), "Several compatible connections must require an explicit choice.");

    model.next_session();
    model.refresh(concurrent, read);

    require(model.session == 1, "Tab must select a connection without running an action.");

    model.refresh({}, read);
    concurrent.front().number = 99;
    concurrent.front().protocol = 769;
    const auto filter_for = [](const string& source) {
        TuiScripts scripts;
        scripts.open({});
        scripts.key('n');
        m1tmc::test::paste_text(scripts, source);
        return scripts.session_filter();
    };
    const auto observe = filter_for("protocol 772\non packet any\nshow 1\nend");
    const auto send = filter_for("protocol 772\nsend c2s 52 0001");
    const auto login = filter_for("protocol 772\non packet clientbound in login\nshow 1\nend");
    require(observe && send && login && !filter_for("show 42"), "Only valid scripts requiring a connection should filter the selection.");
    concurrent.back().identity = "inspected";
    model.refresh(concurrent, read, send);

    require(model.session == 2, "Script selection must automatically resolve the only compatible protocol.");

    concurrent.back().ready = false;
    concurrent.back().encrypted = false;
    model.refresh(concurrent, read, send);
    require(!model.session, "Offline observation must never make a connection eligible to send.");
    model.refresh(concurrent, read, observe);
    model.refresh(concurrent, read, observe);
    require(model.session == 2, "Packet observers must retain an inspected offline connection across refreshes.");

    concurrent.back().state = ProtocolState::Login;
    model.refresh(concurrent, read, observe);
    require(!model.session, "Play observations must not attach during login.");
    model.refresh(concurrent, read, login);
    require(model.session == 2, "A login handler must be able to select a matching connection during login.");

    model.refresh({}, read);
    model.refresh({concurrent.front()}, read);

    require(model.session == 99 && !contains_line(model.connection_status(), "99"), "Reconnection must follow the new connection without exposing its internal number.");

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
    require(
        reads == 1 &&
        model.paused &&
        model.history.entries[model.selected].sequence == selected,
        "A paused selection must remain stable while high-volume ingestion evicts its source from retained history."
    );
    require(!history.find(selected) && history.snapshot({}).retained == 32, "Pausing the view must not stop ingestion or bounded retention.");

    model.toggle_pause();
    model.refresh(sessions, read);

    require(model.history.entries.front().sequence == 2048 && model.selected == 0, "Resuming must follow the newest retained packet.");

    model.toggle_bookmarks();

    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == selected, "Pins must preserve their snapshot across ordinary history eviction.");

    model.refresh({}, read);

    require(model.history.entries.empty() && !model.session, "Disconnect must release session-bound pinned snapshots.");
}

void test_packet_empty_states() {
    TuiModel model;
    const auto empty = [](auto, const auto&) { return m1tmc::PacketHistorySnapshot{}; };
    model.refresh({}, empty);

    require(model.render(120, 30).primary.title.contains("No active Minecraft connection"), "An empty disconnected list must not imply that observation is running.");

    vector<SessionSnapshot> sessions{{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    model.refresh(sessions, empty);

    require(contains_line(model.render(120, 30).primary.lines, "No Play packets retained yet"), "An inspecting Play session must distinguish an unobserved packet list from disconnection.");

    model.toggle_pause();

    require(contains_line(model.render(120, 30).primary.lines, "Paused snapshot is empty"), "An empty paused snapshot must explain how to resume.");

    model.set_name_filter("missing");
    model.refresh(sessions, empty);

    require(contains_line(model.render(120, 30).primary.lines, "No packets match"), "Filtered emptiness must remain distinct from missing observations.");

    sessions.front().inspecting = false;
    model.refresh(sessions, empty);

    require(contains_line(model.render(120, 30).primary.lines, "inspection unavailable"), "A relay session must not promise decoded packet observation.");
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

    require(history.snapshot(filter).entries.size() == 1 && history.snapshot(filter).entries.front().sequence == 2, "All filters must combine with inclusive byte bounds.");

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
    require(
        !model.set_size_filter("3:2") &&
        model.filter.minimum_bytes == 2 &&
        model.filter.maximum_bytes == 2,
        "Invalid ranges must not partially change the filter."
    );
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

    require(contains_line(model.render(80, 24).primary.lines, "join the local address"), "The empty packet view must distinguish a missing connection from filters.");

    SessionSnapshot session{1, ProtocolState::Login, {}, false, false};
    model.refresh({session}, empty);

    auto page = model.render(79, 24);

    require(
        contains_line(model.status_lines(), "Encryption: not enabled") &&
        contains_line(page.status, "Sending: unavailable") &&
        contains_line(page.secondary.lines, "Waiting for Play packets."),
        "Login status must not imply encrypted or send-ready traffic."
    );

    session.state = ProtocolState::Play;
    session.inspecting = false;
    model.refresh({session}, empty);
    page = model.render(79, 24);

    require(contains_line(page.status, "Forward only") && contains_line(page.secondary.lines, "without packet inspection"), "Relay sessions must explain why packet history is unavailable.");

    session.inspecting = true;
    session.encrypted = true;
    session.ready = true;
    session.protocol = 772;
    model.refresh({session}, empty);

    require(model.connection_status().size() == 1, "A single connection must use a compact summary; encryption details remain on Status.");

    m1tmc::TuiPageAreas areas;
    page = model.render(79, 24);
    m1tmc::render_tui_page(page, 79, 24, &areas);

    require(
        page.stacked &&
        areas.primary.box.y_max < areas.secondary.box.y_min &&
        areas.secondary.visible_rows > 0,
        "A narrow packet view must stack a readable full-width details pane below its list."
    );

    page = model.render(119, 40);
    m1tmc::render_tui_page(page, 119, 40, &areas);

    require(
        !page.stacked &&
        areas.primary.box.x_max < areas.secondary.box.x_min &&
        areas.secondary.visible_rows > 0,
        "A wide packet view must preserve independent list and detail panes."
    );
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

    require(
        contains_line(lines, "Last observed:") &&
        contains_line(lines, "Encryption: enabled") &&
        contains_line(lines, "current phase unavailable") &&
        contains_line(lines, "this connection: c2s 123 B") &&
        contains_line(lines, "2 writes | 64 B"),
        "Raw encrypted relay status must distinguish wire encryption, last-observed phase, per-connection socket writes and current queued writes."
    );

    SessionSnapshot next{2, ProtocolState::Play, 773, true, true};
    model.refresh({next}, read);
    lines = model.operational_status();

    require(
        !contains_line(lines, "123 B") &&
        !contains_line(lines, "Last observed:") &&
        contains_line(lines, "c2s 0 B"),
        "Reconnects must replace old byte counts and unavailable-phase labels with the new connection's values."
    );

    model.refresh({}, read);

    require(contains_line(model.operational_status(), "No active Minecraft") && !contains_line(model.operational_status(), "Encryption:"), "Disconnected status must not retain the previous connection's encryption state.");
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

    require(contains_line(hidden.primary.lines, "c2s 0x34 held_item_slot") && hidden.primary.selected.has_value(), "Hidden must list type rules using protocol names.");
    require(model.history.entries.empty() && !model.packet_list_visible(), "Hidden must not retain or display a second packet stream.");
    require(contains_line(model.status_lines(), "Open Live or watched traffic to see history counters"), "Type lists must not report their empty packet snapshot as empty retained history.");

    model.toggle_pause();

    require(!model.paused, "Pausing a rule list must do nothing.");

    model.select_packet_view(TuiPacketView::Watchlist);
    model.open_watched_type();
    model.refresh(sessions, read);

    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == 1, "Watched traffic must filter before snapshot limits, ignoring hidden rules and all Live filters.");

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

    require(model.history.entries.size() == 100 && model.history.entries.front().context.direction == PacketDirection::ServerToClient, "Watched traffic must distinguish identical IDs in opposite directions and retain normal bounds.");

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

    PacketHistory mixed;
    auto play = packet(1, PacketDirection::ClientToServer, 0);
    auto login = packet(2, PacketDirection::ClientToServer, 0);
    login.original.context.state = ProtocolState::Login;
    login.original.name = "login_start";
    mixed.record(play);
    mixed.record(login);
    auto read_mixed = [&mixed](auto, const auto& filter) {
        return mixed.snapshot(filter);
    };

    model.select_packet_view(TuiPacketView::Live);
    model.clear_filters();
    require(model.set_watches("") && model.set_exclusions("c2s:0"), "The setup test must hide only the matching Play type.");
    model.refresh(sessions, read_mixed);
    require(model.history.entries.size() == 1 && contains_line(model.render(120, 30).primary.lines, "login_start"), "Live history must retain the observed login name despite a hidden Play ID.");

    model.watch_selected_type();
    model.hide_selected_type();
    require(model.watches_text().empty() && model.exclusions_text() == "c2s:0x0", "Selecting a setup packet must not create a Play rule.");

    require(model.set_watches("c2s:0"), "A Play type with a reused ID must remain watchable.");
    model.select_packet_view(TuiPacketView::Watchlist);
    model.open_watched_type();
    model.refresh(sessions, read_mixed);
    require(model.history.entries.size() == 1 && model.history.entries.front().sequence == 1, "A watched Play ID must exclude setup packets with the same ID.");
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

    require(
        visible.find("fully decoded layout") != string::npos &&
        visible.find("x: 100") != string::npos &&
        visible.find("@0+8") != string::npos,
        "Packet pane must show structured coordinates and byte ranges."
    );
    require(visible.find("hasHorizontalCollision: true") != string::npos, "Nested flags must remain reachable by detail scrolling.");
}

}
