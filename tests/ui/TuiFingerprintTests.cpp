// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TerminalTestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "codec/VarInt.hpp"
#include "control/FingerprintInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "ui/terminal/TerminalUi.hpp"
#include "ui/workspaces/TuiFingerprint.hpp"

#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::type_keys;
using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_width;

using boost::asio::io_context;
using boost::asio::signal_set;
using boost::asio::steady_timer;
using m1tmc::describe_fingerprint_packet;
using m1tmc::DraftCommand;
using m1tmc::DraftWorkspaceAccess;
using m1tmc::FingerprintCollector;
using m1tmc::FingerprintFindingKind;
using m1tmc::FingerprintLimits;
using m1tmc::FingerprintSignal;
using m1tmc::FingerprintSnapshot;
using m1tmc::FingerprintSource;
using m1tmc::FingerprintWorkspaceAccess;
using m1tmc::PacketDirection;
using m1tmc::PacketHistorySnapshot;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalUi;
using m1tmc::TuiFingerprint;
using nlohmann::json;
using std::byte;
using std::cerr;
using std::cout;
using std::exception;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::optional;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

FingerprintSource source(ProtocolState state, uint64_t session, uint64_t sequence = 0) {
    FingerprintSource result;
    result.session = session;
    result.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, state, PacketDirection::ServerToClient};

    if (state == ProtocolState::Status) {
        result.packet_id = 0;
    } else if (state == ProtocolState::Configuration) {
        result.packet_id = m1tmc::test::v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    } else {
        result.packet_id = m1tmc::test::v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    }

    result.timestamp_unix_us = static_cast<int64_t>(100 + sequence);

    if (state == ProtocolState::Play) {
        result.play_sequence = sequence;
    }

    return result;
}

struct FingerprintFixture {
    FingerprintCollector collector;
    vector<SessionSnapshot> sessions{{2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}};
    optional<FingerprintSnapshot> overridden;

    size_t reads = 0;
    size_t draft_commands = 0;

    explicit FingerprintFixture(FingerprintLimits limits = {}) : collector(limits) {
        status("original description");
        custom(ProtocolState::Configuration, "minecraft:brand", m1tmc::test::encode_minecraft_string("Paper"));
        custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Paper"), 900);
        custom(ProtocolState::Play, "example:opaque", {byte{255}, byte{0}, byte{65}}, 901);
        custom(ProtocolState::Configuration, "minecraft:register", m1tmc::test::packet_bytes("example:registered"));
    }

    void status(string_view description, uint64_t timestamp = 100) {
        const json document{
            {"version", {{"name", "Paper 1.21.8"}, {"protocol", MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8}}},
            {"enforcesSecureChat", true},
            {"description", description}
        };
        auto context = source(ProtocolState::Status, 1);
        context.timestamp_unix_us = static_cast<int64_t>(timestamp);
        collector.record(m1tmc::test::encode_minecraft_string(document.dump()), context);
    }

    void custom(ProtocolState state, string_view channel, const vector<byte>& data = {}, uint64_t sequence = 0) {
        auto payload = m1tmc::test::encode_minecraft_string(channel);
        payload.insert(payload.end(), data.begin(), data.end());
        collector.record(payload, source(state, 2, sequence));
    }

    FingerprintWorkspaceAccess access() {
        return {[this] {
            ++reads;

            return overridden ? *overridden : collector.snapshot();
        }};
    }

    DraftWorkspaceAccess drafts() {
        DraftWorkspaceAccess result;
        result.change = [this](uint64_t, const DraftCommand&) -> expected<void, string> {
            ++draft_commands;

            return unexpected("Unexpected draft change.");
        };
        result.send = [this](uint64_t, uint64_t) -> expected<uint64_t, string> {
            ++draft_commands;

            return unexpected("Unexpected draft send.");
        };
        return result;
    }
};

void select_finding(TuiFingerprint& browser, uint64_t session, FingerprintFindingKind kind, string_view key, string_view value) {
    browser.navigate(-2147483647);

    for (size_t index = 0; index < 384; ++index) {
        const auto* finding = browser.selected_finding();

        if (
            finding &&
            finding->session == session &&
            finding->kind == kind &&
            finding->key == key
        ) {
            const auto page = browser.render(40, 180);

            if (std::ranges::any_of(page.actions, [](const auto& action) { return action.label == "Enter Expand group"; })) {
                browser.key('\r');
                browser.navigate(-2147483647);
                continue;
            }
            if (finding->value == value) {
                return;
            }
        }

        browser.navigate(1);
    }

    throw runtime_error("Finding selection was unavailable: session " + to_string(session) + " " + string(key) + "=" + string(value));
}

void select_evidence(TuiFingerprint& browser, ProtocolState state) {
    for (size_t index = 0; index < 128; ++index) {
        const auto* evidence = browser.selected_evidence();

        if (evidence && evidence->first.context.state == state) {
            return;
        }

        browser.navigate(1);
    }

    throw runtime_error("Evidence selection was unavailable.");
}

void add_completion_fixture(FingerprintFixture& fixture) {
    vector<byte> query{byte{7}};
    const auto input = m1tmc::test::encode_minecraft_string("/vu");
    query.insert(query.end(), input.begin(), input.end());

    auto request = source(ProtocolState::Play, 2, 960);
    request.context.direction = PacketDirection::ClientToServer;
    request.packet_id = m1tmc::test::v772::SERVERBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    fixture.collector.record(query, request);

    vector<byte> reply{byte{7}, byte{1}, byte{2}, byte{1}};
    const auto value = m1tmc::test::encode_minecraft_string("vulcan");
    reply.insert(reply.end(), value.begin(), value.end());
    reply.push_back(byte{0});

    auto response = source(ProtocolState::Play, 2, 961);
    response.packet_id = m1tmc::test::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    fixture.collector.record(reply, response);
}

void add_command_fixture(FingerprintFixture& fixture) {
    vector<byte> tree{byte{3}, byte{0}, byte{2}, byte{1}, byte{2}, byte{1}, byte{0}};
    const auto vulcan = m1tmc::test::encode_minecraft_string("vulcan");
    tree.insert(tree.end(), vulcan.begin(), vulcan.end());
    tree.insert(tree.end(), {byte{1}, byte{0}});

    const auto home = m1tmc::test::encode_minecraft_string("essentials:home");
    tree.insert(tree.end(), home.begin(), home.end());
    tree.push_back(byte{0});

    auto provenance = source(ProtocolState::Play, 2, 950);
    provenance.packet_id = m1tmc::test::v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER;
    fixture.collector.record(tree, provenance);

    vector<byte> response{byte{7}, byte{1}, byte{0}, byte{2}};

    for (const string_view suggestion : {"vulcan", "Alice"}) {
        const auto value = m1tmc::test::encode_minecraft_string(suggestion);
        response.insert(response.end(), value.begin(), value.end());
        response.push_back(byte{0});
    }

    provenance.play_sequence = 951;
    provenance.packet_id = m1tmc::test::v772::CLIENTBOUND_TAB_COMPLETE_PACKET_IDENTIFIER;
    fixture.collector.record(response, provenance);
}

void test_summary_and_grouped_rows() {
    FingerprintFixture fixture;
    TuiFingerprint browser(fixture.access());

    browser.open();
    select_finding(browser, 2, FingerprintFindingKind::Advertised, "minecraft:brand", "Paper");

    for (const std::size_t columns : {80, 120, 160}) {
        const auto page = browser.render(40, columns);
        const auto& row = page.primary.lines[*page.primary.selected];

        require(
            row.contains("Report") &&
            row.contains("#2") &&
            row.contains("Paper") &&
            !row.contains("Recorded connection"),
            "Each grouped row must identify its kind, source and value without repeated prose."
        );
        require(
            contains_line(page.secondary.lines, "Classification: Server-reported value") &&
            contains_line(page.secondary.lines, "Recorded connection: 2") &&
            contains_line(page.secondary.lines, "Server brand: \"Paper\"") &&
            !contains_line(page.secondary.lines, "Evidence IDs:"),
            "The summary must show the server report and source without duplicating technical details."
        );
    }

    browser.key('m');

    require(contains_line(browser.render(40, 160).secondary.lines, "Evidence IDs:"), "Technical disclosure must retain original evidence identifiers.");

    browser.key('m');
    browser.key('\r');

    require(browser.selected_evidence() && browser.selected_evidence()->first.session == 2, "Selecting a structured finding must still open its own original supporting evidence.");
}

void test_categories_and_readable_findings() {
    FingerprintFixture fixture;
    auto access = fixture.access();
    access.target = "example.org:25565";

    TuiFingerprint browser(access);

    browser.open();
    browser.key('m');

    const auto initial = fixture.collector.snapshot();

    for (const std::size_t columns : {80, 120, 160}) {
        const auto screen = render_test_page(browser.render(40, columns), columns, 40);

        require(contains_line(screen, "Server |") && contains_line(screen, "Classification:"), "Server findings must retain their classification in stacked and side-by-side layouts.");
    }
    require(contains_line(render_test_page(browser.render(24, 60), 60, 24), "Resize"), "Narrow Server rendering must use the existing Workbench resize fallback.");

    auto page = browser.render(40, 180);

    require(std::ranges::none_of(page.primary.lines, [](const auto& line) { return line.starts_with("Server claim |") || line.starts_with("Inference ("); }), "Finding rows must lead with useful facts, with classification retained in details.");
    require(
        page.sections.size() == 5 &&
        page.sections.front().active &&
        page.primary.title == "All findings",
        "Server categories must expose an active all-findings view by default."
    );
    require(contains_line(page.secondary.lines, "Target: \"example.org:25565\"") && contains_line(page.secondary.lines, "source connection may have closed"), "The target and source session meaning must be explicit.");

    for (const auto& [key, kind] :
         {std::pair{'2', FingerprintFindingKind::Observed}, {'3', FingerprintFindingKind::Advertised}, {'4', FingerprintFindingKind::Inferred}}) {
        browser.key(key);
        page = browser.render(40, 180);

        require(!page.primary.lines.empty() && page.sections[static_cast<size_t>(key - '1')].active, "Selecting a category must update the active mouse control.");

        for (size_t row = 0; row < page.primary.lines.size(); ++row) {
            require(browser.selected_finding() && browser.selected_finding()->kind == kind, "A category must show only findings with its actual analysis classification.");
            require(!page.primary.lines[row].starts_with("s1 ") && !page.primary.lines[row].starts_with("s2 "), "Finding labels must replace session shorthand with readable classifications and field names.");

            browser.navigate(1);
        }
    }

    browser.key('4');
    browser.navigate(-2147483647);
    select_finding(browser, 1, FingerprintFindingKind::Inferred, "software.family", "Paper");
    page = browser.render(40, 180);

    require(
        contains_line(page.primary.lines, "Paper") &&
        contains_line(page.primary.lines, "Inferred") &&
        contains_line(page.primary.lines, "#1") &&
        browser.selected_finding()->confidence == m1tmc::FingerprintConfidence::Low &&
        contains_line(page.secondary.lines, "Server-reported version: Paper 1.21.8") &&
        !contains_line(page.secondary.lines, "Hint strength") &&
        !contains_line(page.secondary.lines, "probability"),
        "A Status inference must show the actual version string instead of the internal rating."
    );

    browser.navigate(-2147483647);
    select_finding(browser, 2, FingerprintFindingKind::Inferred, "software.family", "Paper");

    page = browser.render(40, 180);
    require(
        browser.selected_finding()->confidence == m1tmc::FingerprintConfidence::Medium &&
        contains_line(page.secondary.lines, "Server brand: Paper") &&
        !contains_line(page.secondary.lines, "Moderate") &&
        !contains_line(page.secondary.lines, "Unverified"),
        "The medium-confidence inference must identify the server brand without a rating or disclaimer."
    );

    browser.key('3');
    select_finding(browser, 2, FingerprintFindingKind::Advertised, "minecraft:brand", "Paper");
    page = browser.render(40, 180);

    require(
        contains_line(page.secondary.lines, "Classification: Server-reported value") &&
        !browser.selected_finding()->confidence &&
        !contains_line(page.secondary.lines, "Hint strength:"),
        "Brand claims must not acquire an inference score merely because they share an inferred value."
    );

    browser.key('2');
    browser.key('/');
    type_keys(browser, "pAyLoAd ChAnNeL\n");

    require(browser.selected_finding() && browser.selected_finding()->key == "custom_payload.channel", "Friendly field names must be searchable, case-insensitively, with the category applied.");

    browser.key('4');

    require(!browser.selected_finding() && contains_line(browser.render(40, 180).secondary.lines, "No findings in this selection."), "An empty selection must describe the filter result without claiming software absence.");

    browser.key('x');
    browser.key('/');
    type_keys(browser, "software.family\n");
    browser.key('2');

    require(!browser.selected_finding(), "Text searches must remain combined with the selected category.");

    browser.key('e');

    require(browser.selected_evidence() && browser.selected_evidence()->value.contains("Paper"), "All-evidence mode must resolve text-matching findings independently of the category filter.");

    browser.key('4');

    require(browser.selected_finding() && browser.selected_finding()->kind == FingerprintFindingKind::Inferred, "Selecting a category from evidence must return to findings without retaining a stale parent.");

    browser.key('x');
    browser.key('5');

    require(!browser.selected_finding(), "Consistent retained claims must not invent conflicts.");

    browser.key(' ');
    fixture.custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Fabric"), 902);
    browser.refresh();

    require(browser.selected_finding() && browser.selected_finding()->kind == FingerprintFindingKind::Conflict, "Live collection must populate an empty conflict category when contradictory claims arrive.");

    browser.key('1');

    require(browser.selected_finding()->kind == FingerprintFindingKind::Conflict, "All findings must surface contradictions before candidate explanations.");

    browser.key('5');
    browser.key('\r');

    require(browser.selected_evidence() && browser.selected_evidence()->first.session == 2, "A conflict must open supporting originals from its own source session.");

    const auto before = *browser.selected_evidence();
    browser.key('3');

    require(!browser.selected_evidence() && browser.selected_finding()->kind == FingerprintFindingKind::Advertised, "Category changes must clear supporting-evidence selection.");

    browser.key('\t');

    require(
        browser.selected_finding() &&
        browser.selected_finding()->session == 1 &&
        browser.selected_finding()->kind == FingerprintFindingKind::Advertised,
        "Session cycling must preserve the category while isolating its source connection."
    );

    browser.key('4');
    browser.key('\t');

    require(
        browser.selected_finding() &&
        browser.selected_finding()->session == 2 &&
        browser.selected_finding()->kind == FingerprintFindingKind::Inferred,
        "Inference confidence must remain scoped to the selected retained session."
    );

    browser.key('/');
    browser.paste_character('3');

    require(browser.input_active() && browser.render(40, 180).sections.empty(), "Category shortcuts must remain literal text while a filter prompt is open.");

    browser.cancel_input();
    browser.key('l');

    require(browser.render(40, 180).sections.front().active, "Returning to live data must reset category, filter and old evidence overlays.");
    require(
        !fixture.draft_commands &&
        fixture.collector.find(before.id)->sample.payload == before.sample.payload &&
        fixture.collector.find(initial.entries.front().id)->sample.payload == initial.entries.front().sample.payload,
        "Categorizing and browsing must never mutate received samples or issue draft/send commands."
    );
}

void test_findings_and_closed_sessions() {
    FingerprintFixture fixture;
    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');

    auto screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains_line(screen, "Server | Findings") && contains_line(screen, "All retained connections"), "The browser must include retained closed Status and active Play sessions by default.");

    select_finding(browser, 1, FingerprintFindingKind::Inferred, "software.family", "Paper");

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Server-reported version: Paper 1.21.8"), "The Status inference must show the version supplied by the server.");

    browser.key('\r');

    require(
        browser.selected_evidence() &&
        browser.selected_evidence()->id == 1 &&
        browser.selected_evidence()->first.session == 1,
        "Finding evidence must resolve exact global IDs in its own source session."
    );

    browser.key('\r');
    screen = render_test_page(browser.render(40, 180), 180, 40);

    require(
        contains_line(screen, "Server | Original reply") &&
        contains_line(screen, "Original Status JSON") &&
        contains_line(screen, "original description"),
        "Closed-session Status inspection must show the original response body."
    );
    require(!contains_line(screen, "play-sequence="), "Status evidence must not invent a Play sequence.");

    fixture.sessions.clear();
    browser.refresh();

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "original description"), "Closing the Minecraft connection must not clear fingerprint packet snapshots.");

    browser.key('b');
    browser.key('b');

    require(
        browser.selected_finding() &&
        browser.selected_finding()->key == "software.family" &&
        browser.selected_finding()->session == 1,
        "Back must restore the finding that opened the evidence list."
    );

    browser.key('\t');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Recorded connection 1") && browser.selected_finding()->session == 1, "Tab must include a retained Status session that is no longer active.");

    browser.key('\t');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Recorded connection 2") && browser.selected_finding()->session == 2, "Tab must keep findings scoped to one selected retained session.");

    browser.key('\t');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "All retained connections"), "Tab must cycle back to the all-session view.");
}

void test_owned_packets_and_read_only_bytes() {
    FingerprintFixture fixture;
    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    select_finding(browser, 2, FingerprintFindingKind::Inferred, "software.family", "Paper");
    browser.key('\r');

    require(browser.selected_evidence()->first.context.state == ProtocolState::Configuration, "The initial brand evidence must retain its Configuration context.");

    browser.key('u');

    auto screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains_line(screen, "Bytes |") && contains_line(screen, "state=configuration"), "Configuration byte inspection must identify its actual state and custom-payload envelope.");

    require(browser.go_back(), "Esc must first close byte inspection without leaving its packet.");
    require(browser.go_back(), "Esc must then return to the supporting evidence list.");

    select_evidence(browser, ProtocolState::Play);

    const auto evidence_id = browser.selected_evidence()->id;
    browser.key('u');
    browser.escape("\x1b[C");
    browser.key('e');
    screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains_line(screen, "Payload offset 1") && contains_line(screen, "Read-only snapshot"), "The nested byte inspector must route navigation and reject editing original evidence.");

    const auto reads = fixture.reads;

    for (size_t index = 0; index < 140; ++index) {
        fixture.custom(ProtocolState::Play, "example:evict" + to_string(index), {}, index + 1000);
    }

    require(!fixture.collector.find(evidence_id), "The backend fixture must evict the evidence sample.");

    browser.refresh();

    require(fixture.reads == reads && browser.selected_evidence()->id == evidence_id, "A pinned UI sample must survive collector and history eviction without repeated lookups.");

    browser.key('u');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "play-sequence=900"), "Pinned packet details must preserve their original Play sequence.");

    browser.key('b');
    browser.key(' ');

    require(!browser.selected_evidence() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "Supporting observations were evicted"), "Resuming must explain eviction and drop stale finding/evidence selection.");
}

void test_filters_and_live_updates() {
    FingerprintFixture fixture;
    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    browser.key('/');
    type_keys(browser, "pApEr\n");

    require(browser.selected_finding() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "Filter: pApEr"), "Finding filtering must accept case-insensitive values.");

    browser.key('e');

    require(browser.selected_evidence() && browser.selected_evidence()->value.contains("Paper"), "All-evidence mode must apply the same value filter.");

    browser.key('/');
    browser.key(21);
    type_keys(browser, "example:opaque\n");

    require(browser.selected_evidence() && browser.selected_evidence()->value == "example:opaque", "Raw evidence filtering must expose unknown observed channels.");

    browser.key('\r');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Channel data is undecoded"), "Unknown channel inspection must not fabricate semantic fields or plugin identities.");

    browser.key('b');
    browser.key('x');
    browser.key('e');

    const auto reads = fixture.reads;
    fixture.custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Fabric"), 902);
    browser.refresh();

    require(fixture.reads == reads && browser.render(40, 180).primary.paused, "Paused research views must keep their selection stable during traffic.");

    browser.key(' ');
    select_finding(browser, 2, FingerprintFindingKind::Conflict, "software.family", "multiple candidates");

    const auto resumed = render_test_page(browser.render(40, 180), 180, 40);
    require(contains_line(resumed, "Server brand: Paper") && contains_line(resumed, "Server brand: Fabric"), "Resuming must show both conflicting server brands.");

    browser.key('/');
    type_keys(browser, string(129, 'q'));
    browser.key('\n');

    require(browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "Input exceeds"), "Overlong filter input must not silently apply a truncated search.");

    browser.key(21);
    browser.paste_character(27);
    browser.paste_character('\n');
    type_keys(browser, "fabric\n");

    require(browser.selected_finding() && browser.selected_finding()->value == "Fabric", "Pasted control characters must not trigger navigation or corrupt the filter.");
}

void test_collector_lookup_and_inspection() {
    FingerprintFixture fixture;
    auto first = fixture.collector.find(1);

    require(
        first &&
        !fixture.collector.find(0) &&
        !fixture.collector.find(999999),
        "Evidence lookup must use exact retained IDs and reject missing IDs."
    );

    const auto payload = first->sample.payload;
    first->sample.payload.clear();

    require(fixture.collector.find(1)->sample.payload == payload, "Evidence lookup must return an owning copy.");

    fixture.status("later description", 200);

    const auto original = describe_fingerprint_packet(*fixture.collector.find(1));

    require(
        original.contains("original description") &&
        !original.contains("later description") &&
        original.contains("observations=2") &&
        original.contains("timestamp_unix_us=200"),
        "Repeated claims must expose first/last provenance while inspecting only the first original sample."
    );

    fixture.custom(ProtocolState::Play, "minecraft:brand", {byte{2}, byte{255}, byte{255}}, 903);

    const auto snapshot = fixture.collector.snapshot();
    const auto invalid = std::ranges::find_if(snapshot.entries, [](const auto& entry) {
        return entry.signal == FingerprintSignal::PayloadChannel && entry.value == "minecraft:brand" && entry.first.context.state == ProtocolState::Play;
    });

    require(invalid != snapshot.entries.end() && invalid->sample.payload != vector<byte>{}, "Malformed inner brand traffic must retain the actual first channel sample.");
}

void test_limits_and_safe_rendering() {
    FingerprintFixture fixture;
    fixture.custom(ProtocolState::Play, "example:large", vector<byte>(65537, byte{42}), 904);

    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    select_finding(browser, 2, FingerprintFindingKind::Observed, "custom_payload.channel", "example:large");
    browser.key('\r');
    browser.key('u');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "limited to 64 KiB") && browser.selected_evidence()->sample.payload.size() > 65536, "Large original samples must remain visible while byte inspection enforces its limit.");

    fixture.custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Paper\n\033[2J"), 905);
    browser.close();
    browser.open();
    browser.key('m');
    select_finding(browser, 2, FingerprintFindingKind::Advertised, "minecraft:brand", "Paper\n\033[2J");
    browser.key('\r');
    browser.key('\r');

    for (const size_t columns : {80, 120, 200}) {
        const auto screen = render_test_page(browser.render(40, columns), columns, 40);

        for (const auto& line : screen) {
            require(screen_width(line) < columns && std::ranges::all_of(line, [](unsigned char value) { return value >= 32 && value != 127; }), "Fingerprint screens must fit the terminal and neutralize control characters.");
        }
    }

    require(contains_line(render_test_page(browser.render(40, 200), 200, 40), "Paper\\n\\u001b[2J"), "Control characters in server brands must remain visibly escaped in packet details.");
    require(render_test_page(browser.render(10, 60), 60, 10).size() == 1, "Small terminals must show a resize message.");

    TuiFingerprint disabled;
    disabled.open();

    require(!disabled.selected_finding() && contains_line(render_test_page(disabled.render(40, 180), 180, 40), "Start a connection"), "Missing workspace access must not invent findings.");

    fixture.overridden = fixture.collector.snapshot();

    for (auto& evidence : fixture.overridden->entries) {
        evidence.first.context.direction = PacketDirection::ClientToServer;
    }

    browser.close();
    browser.open();
    browser.key('m');
    browser.key('e');
    browser.key('\r');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "source of this evidence doesn't match"), "Invalid source provenance must reject original-packet lookup.");
}

void test_malformed_and_large_packet_display() {
    FingerprintCollector collector;
    auto malformed = m1tmc::test::encode_minecraft_string("minecraft:brand");
    malformed.insert(malformed.end(), {byte{2}, byte{255}, byte{255}});
    collector.record(malformed, source(ProtocolState::Play, 2, 999));

    const auto evidence = collector.find(1);

    require(evidence && describe_fingerprint_packet(*evidence).contains("Malformed brand data"), "Malformed inner brand data must remain opaque and must not become a false readable brand.");

    auto status = *evidence;
    status.first = status.last = source(ProtocolState::Status, 1);
    status.sample.identifier = 0;
    status.sample.payload = {byte{255}};

    require(describe_fingerprint_packet(status).contains("Malformed Status string envelope"), "Truncated Status envelopes must produce a readable failure without parsing arbitrary data.");

    status.sample.payload = m1tmc::test::encode_minecraft_string(string(40, '[') + "0" + string(40, ']'));

    require(describe_fingerprint_packet(status).size() < 4096, "Deep JSON must be rendered as bounded escaped text rather than recursively formatted.");

    status.sample.payload = m1tmc::test::encode_minecraft_string(string(32769, 'x'));

    require(describe_fingerprint_packet(status).contains("JSON exceeds the 32 KiB display limit"), "Large documents must expose their display limit while retaining the original packet bytes.");

    status.sample.payload.resize(128 * 1024 + 1);

    require(describe_fingerprint_packet(status).contains("128 KiB evidence inspection limit"), "Oversized packet lookup results must be rejected before decoding.");
}

void test_saved_snapshots_and_comparison() {
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-tui-fingerprint-" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);

    struct Cleanup {
        std::filesystem::path path;

        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};

    const auto baseline = (directory / "baseline sample.json").string();
    FingerprintFixture fixture;
    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    browser.key('c');

    require(!browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "Select one current session"), "Comparisons must require one current session rather than pool Status and Play connections.");

    browser.key('4');
    browser.key('/');
    type_keys(browser, "software.family\n");
    browser.key('s');

    require(browser.render(40, 180).message.contains("even when filtered"), "Export must explain that view filters do not limit the saved session evidence.");

    type_keys(browser, baseline + '\n');

    require(!browser.input_active() && m1tmc::load_fingerprint_archive(baseline).has_value(), "TUI export must accept paths with spaces and retain all selected sessions.");
    require(m1tmc::load_fingerprint_archive(baseline)->snapshot.entries.size() == fixture.collector.snapshot().entries.size(), "A category and text filter must not silently discard evidence from exports.");

    browser.key('s');
    type_keys(browser, baseline + '\n');

    require(browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "never overwritten"), "Failed export must retain the prompt and preserve the existing file.");

    browser.cancel_input();
    browser.key('o');
    type_keys(browser, baseline + '\n');

    auto screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains_line(screen, "saved snapshot") && !browser.input_active(), "TUI import must show a frozen saved snapshot.");

    const auto reads = fixture.reads;
    fixture.custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Fabric"), 902);
    browser.refresh();
    browser.key(' ');

    require(fixture.reads == reads && !contains_line(render_test_page(browser.render(40, 180), 180, 40), "multiple candidates"), "Saved snapshots must not silently resume live collection or acquire later claims.");

    browser.key('e');
    select_evidence(browser, ProtocolState::Status);
    browser.key('\r');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "original description"), "Imported first original samples must remain inspectable.");

    browser.key('u');
    browser.key('l');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Bytes |"), "Byte navigation must retain its l key rather than unexpectedly jump to live findings.");

    browser.key('u');
    browser.key('l');
    browser.key('\t');
    browser.key('\t');
    browser.key('c');
    type_keys(browser, baseline + '\n');

    require(browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "Baseline sessions: 1 2"), "A multi-session baseline must prompt for an independent source session.");

    type_keys(browser, "999\n");

    require(browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "No retained evidence"), "Unavailable baseline session choices must remain editable.");

    browser.key(21);
    type_keys(browser, "2\n");
    screen = render_test_page(browser.render(40, 180), 180, 40);

    require(
        !browser.input_active() &&
        contains_line(screen, "Server | comparison") &&
        contains_line(screen, "changed"),
        "Choosing a baseline session must open a frozen comparison against current evidence."
    );

    browser.key('\r');

    const auto* after = browser.selected_evidence();

    require(after && after->first.session == 2, "Comparison Enter must expose supporting originals from the selected side.");

    browser.key('\r');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "after snapshot"), "Comparison packet detail must identify its source side.");

    browser.key('\t');

    const auto* before = browser.selected_evidence();

    require(
        before &&
        before->first.session == 2 &&
        contains_line(render_test_page(browser.render(40, 180), 180, 40), "before snapshot"),
        "Tab must select independent before-side samples, not the live session list."
    );

    browser.key('u');
    browser.key('e');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Read-only snapshot"), "Comparison evidence bytes must reject editing.");

    browser.key('b');
    browser.key('b');
    browser.key('b');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Server | comparison"), "Back must return from comparison evidence to its finding groups.");

    browser.key('o');
    type_keys(browser, (directory / "missing.json").string() + '\n');

    require(browser.input_active() && contains_line(render_test_page(browser.render(40, 180), 180, 40), "readable regular file"), "Import errors must preserve the current comparison and allow retry.");

    browser.cancel_input();

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Server | comparison"), "Cancelling import must return to the existing comparison.");

    browser.key('l');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Server | Findings"), "Live action must discard saved/comparison overlays and restore current collection.");
}

void test_expandable_command_groups() {
    FingerprintFixture fixture;
    add_command_fixture(fixture);

    TuiFingerprint browser(fixture.access());

    browser.open();

    for (size_t row = 0; row < browser.render(30, 120).primary.lines.size(); ++row) {
        if (browser.selected_finding() && browser.selected_finding()->key == "command.root") {
            break;
        }

        browser.navigate(1);
    }

    auto page = browser.render(30, 120);

    require(page.primary.lines[*page.primary.selected].contains("2 values") && contains_line(page.secondary.lines, "Reported commands: 2 values"), "Related root commands must form a session-scoped group with a meaningful count.");

    const auto copied = browser.copy_selection();

    require(
        copied.contains("command.root=\"essentials:home\"") &&
        copied.contains("command.root=\"vulcan\"") &&
        copied.contains("Evidence IDs:"),
        "Group copying must retain exact values and owning evidence references."
    );

    browser.key('\r');
    page = browser.render(30, 120);

    require(page.primary.title == "Reported commands" && page.primary.lines.size() == 2, "Enter must expand groups into individually selectable findings.");

    browser.key('\r');

    require(browser.selected_evidence() && browser.selected_evidence()->first.play_sequence == 950, "Expanded members must open original evidence from their source session.");

    browser.key('b');

    require(browser.render(30, 120).primary.title == "Reported commands", "Back from evidence must return to the expanded group.");
    require(browser.go_back() && browser.render(30, 120).primary.title == "All findings", "Esc must collapse a group before leaving Server.");

    for (const auto& entry : fixture.collector.snapshot().entries) {
        if (entry.signal == FingerprintSignal::CommandTree) {
            select_finding(browser, 2, FingerprintFindingKind::Observed, "command.tree", entry.value);
            page = browser.render(30, 120);

            require(
                page.primary.lines[*page.primary.selected].contains("2 reported root commands") &&
                !page.primary.lines[*page.primary.selected].contains("sha256") &&
                browser.copy_selection().contains(entry.value),
                "Command trees must lead with useful counts while preserving their exact fingerprint for Copy."
            );
        }
    }
}

void test_command_evidence_navigation() {
    FingerprintFixture fixture;
    add_command_fixture(fixture);

    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    browser.key('/');
    type_keys(browser, "essentials:home\n");

    require(browser.selected_finding() && browser.selected_finding()->key == "command.root", "Command searches must expose advertised root literals in the normal fingerprint browser.");

    browser.key('\r');

    require(browser.selected_evidence() && browser.selected_evidence()->signal == FingerprintSignal::CommandTree, "Command findings must select their owning original tree evidence.");

    browser.key('\r');

    require(
        contains_line(render_test_page(browser.render(40, 180), 180, 40), "Name: declare_commands") &&
        contains_line(render_test_page(browser.render(40, 180), 180, 40), "play-sequence=950"),
        "Root inspection must show the original Play packet provenance and actual packet type."
    );

    browser.key('u');
    browser.key('e');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Read-only snapshot") && !fixture.draft_commands, "Command-tree byte inspection must remain read-only.");

    browser.key('b');
    browser.key('b');
    browser.key('b');
    browser.key('/');
    browser.key(21);
    type_keys(browser, "command.suggestion\n");

    require(
        browser.selected_finding() &&
        browser.selected_finding()->value == "Alice" &&
        browser.selected_finding()->kind == FingerprintFindingKind::Observed,
        "Player-name suggestions must remain observed text rather than inferred plugins."
    );

    browser.key('\r');
    browser.key('\r');

    require(
        contains_line(render_test_page(browser.render(40, 180), 180, 40), "Name: tab_complete") &&
        contains_line(render_test_page(browser.render(40, 180), 180, 40), "Transaction: 7"),
        "Autocomplete findings must open their response packet with transaction and range metadata."
    );

    fixture.sessions.clear();
    browser.refresh();

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Alice"), "Command originals must remain inspectable after connection closure.");

    browser.close();

    require(!browser.visible && !fixture.draft_commands, "Closing command inspection must preserve read-only browsing without creating drafts or sending packets.");
}

void test_signature_evidence_navigation() {
    FingerprintFixture fixture;
    add_command_fixture(fixture);

    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    browser.key('/');
    type_keys(browser, "vulcan.command\n");

    const auto* candidate = browser.selected_finding();

    require(
        candidate &&
        candidate->key == "anticheat.candidate" &&
        candidate->value == "Vulcan" &&
        candidate->kind == FingerprintFindingKind::Inferred,
        "Signature identifiers must be searchable without turning candidates into advertised installation facts."
    );

    auto screen = render_test_page(browser.render(50, 200), 200, 50);

    require(
        candidate->confidence == m1tmc::FingerprintConfidence::Low &&
        contains_line(screen, "Command: vulcan") &&
        !contains_line(screen, "Hint strength:") &&
        !contains_line(screen, "Signature") &&
        !contains_line(screen, "m18.") &&
        browser.copy_selection().contains("Command: vulcan") &&
        !browser.copy_selection().contains("confidence") &&
        contains_line(screen, "Reference: https://vulcanac.net/wiki/usage/commands/") &&
        browser.render(50, 200).primary.lines.size() == 1 &&
        candidate->evidence_ids.size() == 1,
        "Technical details and copied findings must keep the matched command and reference without internal identifiers."
    );

    browser.key('\r');
    browser.key('\r');
    screen = render_test_page(browser.render(40, 180), 180, 40);

    require(contains_line(screen, "Name: declare_commands") && contains_line(screen, "play-sequence=950"), "Signature navigation must open the same owning received packet with its sequence provenance.");

    browser.key('u');
    browser.key('e');

    require(contains_line(render_test_page(browser.render(40, 180), 180, 40), "Read-only snapshot") && !fixture.draft_commands, "Identity evidence inspection must not create drafts or send probes.");

    browser.key('b');
    browser.key('b');
    browser.key('b');
    browser.key('/');
    browser.key(21);
    type_keys(browser, "plugin.candidate\n");

    require(browser.selected_finding() && browser.selected_finding()->value == "Essentials family", "Plugin-family candidates must remain available in their own filter group.");

    fixture.sessions.clear();
    browser.refresh();

    require(browser.selected_finding() && browser.selected_finding()->evidence_ids.size() == 1, "Signature evidence must remain inspectable after the source session closes.");

    browser.close();
}

void test_completion_request_navigation() {
    FingerprintFixture fixture;
    add_completion_fixture(fixture);

    TuiFingerprint browser(fixture.access());

    browser.open();
    browser.key('m');
    browser.key('/');
    type_keys(browser, "command.completion.root\n");
    select_finding(browser, 2, FingerprintFindingKind::Observed, "command.completion.root", "vulcan");

    require(browser.selected_finding() && browser.selected_finding()->value == "vulcan", "A transaction-matched root must be discoverable through contextual finding filters.");

    browser.key('\r');

    const auto evidence = *browser.selected_evidence();

    require(evidence.request && contains_line(render_test_page(browser.render(50, 200), 200, 50), "Input: \"/vu\""), "Evidence detail must expose the first matched input and request provenance.");

    browser.key('r');

    auto screen = render_test_page(browser.render(50, 200), 200, 50);

    require(
        contains_line(screen, "Bytes |") &&
        contains_line(screen, "matched request") &&
        contains_line(screen, "c2s"),
        "Request inspection must open the retained client sample rather than the server reply."
    );

    browser.key('e');

    require(contains_line(render_test_page(browser.render(50, 200), 200, 50), "Read-only snapshot") && !fixture.draft_commands, "Request bytes must remain read-only and must not issue sends or drafts.");

    fixture.sessions.clear();
    fixture.collector.close_session(2);
    browser.key('u');

    require(contains_line(render_test_page(browser.render(50, 200), 200, 50), "Input: \"/vu\""), "The pinned request/reply pair must survive session closure.");

    browser.key('u');

    require(contains_line(render_test_page(browser.render(50, 200), 200, 50), "s2c"), "Reply inspection must keep its original server direction after inspecting the request.");

    browser.key('b');
    browser.key('b');
    browser.key('b');
    browser.key('e');
    browser.key('/');
    browser.key(21);
    type_keys(browser, "/vu\n");

    require(browser.selected_evidence() && browser.selected_evidence()->id == evidence.id, "Evidence search must include the retained input without converting client input into a server finding.");

    browser.close();

    require(
        !browser.visible &&
        fixture.collector.find(evidence.id)->request->sample.payload == evidence.request->sample.payload &&
        !fixture.draft_commands,
        "Closing the browser must preserve both samples without mutation."
    );
}

void run_terminal_fixture(bool disconnect, bool commands, bool completion = false, bool conflicts = false) {
    FingerprintFixture fixture;

    if (commands || conflicts) {
        add_command_fixture(fixture);
    }
    if (completion) {
        add_completion_fixture(fixture);
    }
    if (conflicts) {
        fixture.custom(ProtocolState::Play, "minecraft:brand", m1tmc::test::encode_minecraft_string("Fabric"), 902);
    }
    io_context context;
    signal_set signals(context, SIGINT, SIGTERM);
    signals.async_wait([&](const auto&, int) { context.stop(); });
    steady_timer closing(context);

    if (disconnect) {
        closing.expires_after(std::chrono::milliseconds(1500));
        closing.async_wait([&](const auto& error) {
            if (!error) {
                fixture.sessions.clear();
            }
        });
    }

    const m1tmc::test::TerminalRestoreCheck terminal;

    {
        TerminalUi ui(
            context, [&] { return fixture.sessions; }, [](auto, const auto&) { return PacketHistorySnapshot{}; }, fixture.drafts(),
            [&] { return vector<m1tmc::ConnectionStatusLine>{{"Active fixture sessions: " + to_string(fixture.sessions.size())}}; });
        ui.set_fingerprint_workspace(fixture.access());
        ui.start();
        context.run();
    }

    terminal.verify();

    require(!fixture.draft_commands && fixture.collector.find(1)->sample.payload.size() > 0, "Read-only evidence browsing must never issue draft or send commands or mutate packet samples.");

    cout << "Fingerprint terminal restored. No sends.\n";
}

}

int main(int count, char** arguments) {
    try {
        if (count == 2) {
            run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect", string_view(arguments[1]) == "--terminal-commands", string_view(arguments[1]) == "--terminal-context", string_view(arguments[1]) == "--terminal-conflicts");
        } else {
            test_summary_and_grouped_rows();
            test_categories_and_readable_findings();
            test_findings_and_closed_sessions();
            test_owned_packets_and_read_only_bytes();
            test_filters_and_live_updates();
            test_collector_lookup_and_inspection();
            test_limits_and_safe_rendering();
            test_malformed_and_large_packet_display();
            test_saved_snapshots_and_comparison();
            test_expandable_command_groups();
            test_command_evidence_navigation();
            test_signature_evidence_navigation();
            test_completion_request_navigation();
            cout << "Fingerprint browser tests passed.\n";
        }

        return 0;
    } catch (const exception& error) {
        cerr << error.what() << '\n';

        return 1;
    }
}
