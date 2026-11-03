// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/PacketCampaign.hpp"
#include "control/PacketCampaignWorkspace.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#ifdef M1TMC_TEST_TUI
#include "ui/TuiTestSupport.hpp"
#include "ui/workspaces/TuiMutations.hpp"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

#ifdef M1TMC_TEST_TUI
using m1tmc::MutationWorkspaceAccess;
using m1tmc::PacketDraft;
using m1tmc::TuiMutations;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_width;
#endif

using boost::asio::io_context;
using m1tmc::generate_packet_mutations;
using m1tmc::load_packet_campaign_evidence;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::MinecraftPacket;
using m1tmc::PacketCampaignOptions;
using m1tmc::PacketCampaignRunner;
using m1tmc::PacketCampaignStatus;
using m1tmc::PacketCampaignWindowStatus;
using m1tmc::PacketDirection;
using m1tmc::PacketMutationBatch;
using m1tmc::PacketMutationSource;
using m1tmc::parse_packet_campaign_options;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::save_packet_campaign_evidence;
using m1tmc::serialize_packet_campaign_evidence;
using m1tmc::SessionSnapshot;
using m1tmc::test::require;
using m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using nlohmann::json;
using std::byte;
using std::cout;
using std::expected;
using std::ifstream;
using std::int32_t;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::create_directory;
using std::filesystem::exists;
using std::filesystem::path;
using std::filesystem::remove_all;
using std::filesystem::temp_directory_path;

PacketMutationBatch generated() {
    const PacketMutationSource source{1, 81, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer},
        {m1tmc::test::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{2}}}};
    const auto recipe = parse_packet_mutation_recipe("field slotId 0,1");
    const auto batch = generate_packet_mutations(source, *recipe);

    require(batch.has_value(), "Analysis fixture must generate.");

    return *batch;
}

PlayPacketEvent response(string_view name, vector<byte> payload, uint64_t sequence = 201) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.session_id = "capture-session-fixture";
    event.timestamp_unix_us = 123456789;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
    event.original.identifier = -1;
    for (size_t index = 0; index < CLIENTBOUND_PLAY_PACKET_NAMES.size(); ++index) {
        if (CLIENTBOUND_PLAY_PACKET_NAMES[index] == name) {
            event.original.identifier = static_cast<int32_t>(index);
            break;
        }
    }
    event.original.payload = move(payload);

    require(event.original.identifier >= 0, "Fixture packet name must be bundled.");

    return event;
}

struct Fixture {
    io_context context;
    PacketMutationBatch batch = generated();
    vector<MinecraftPacket> sent;
    PacketCampaignRunner runner;

    Fixture()
        : runner(
              context,
              [this](uint64_t, const MinecraftPacket& packet, PacketDirection, uint64_t) -> expected<uint64_t, string> {
                  sent.push_back(packet);
                  return 100 + sent.size();
              },
              [](uint64_t number) -> optional<SessionSnapshot> {
                  return SessionSnapshot{number, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true};
              }) {}

    void start(uint64_t window = 20, size_t last = 2, uint64_t delay = 0) {
        PacketCampaignOptions options{1, last, delay};
        options.response_ms = window;
        const auto result = runner.start(1, batch, options);

        require(result.has_value(), result ? "" : result.error());

        m1tmc::test::run_until(context, [&] { return sent.size() == 1; }, "The first campaign packet must be queued before the deadline.");
    }

    void written(uint64_t sequence = 101) {
        PlayPacketEvent event;
        event.timestamp_unix_us = 123450000;
        event.delivery = PlayPacketDelivery{sequence, true, {}};
        runner.observer()(1, event);
    }

    void observe(const PlayPacketEvent& event, uint64_t session = 1) { runner.observer()(session, event); }
};

void test_window_settings() {
    const auto old = parse_packet_campaign_options("1 2 250");
    const auto current = parse_packet_campaign_options("1 2 250 500");

    require(old && old->response_ms == 0 && current && current->response_ms == 500,
        "Legacy settings must remain write-only and explicit response timing must be retained.");
    require(parse_packet_campaign_options("1 2 0 0").has_value(), "Explicit zero must disable response observation.");

    for (string_view text : {"1 2 0 -1", "1 2 0 10001", "1 64 0 1000", "1 2 0 500 extra", "1 2 0 999999999999999999999"}) {
        require(!parse_packet_campaign_options(text), "Response timing and total scheduled duration must be bounded.");
    }
}

void test_observation_boundaries() {
    Fixture fixture;
    const auto inventory = response("set_slot", {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}});
    fixture.start(30);
    fixture.observe(inventory);

    require(fixture.runner.snapshot().cases[0].responses.observed_packets == 0, "Packets before write confirmation must remain outside the response window.");

    fixture.written();
    fixture.observe(inventory, 2);
    auto injected = inventory;
    injected.injected = true;
    fixture.observe(injected);
    auto client = inventory;
    client.original.context.direction = PacketDirection::ClientToServer;
    fixture.observe(client);
    auto stale = inventory;
    stale.sequence = 100;
    fixture.observe(stale);
    auto other_protocol = inventory;
    other_protocol.original.context.protocol_version = 999;
    fixture.observe(other_protocol);
    auto intercepted = inventory;
    intercepted.interception = m1tmc::PlayPacketInterception{};
    fixture.observe(intercepted);
    fixture.observe(inventory);
    auto result = fixture.runner.snapshot();

    require(result.cases[0].responses.observed_packets == 1 && result.cases[0].responses.inventory_updates == 1,
        "Only original server packets from the selected context must enter the window.");
    require(
        result.cases[0].responses.packets[0].packet.payload == inventory.original.payload && result.cases[0].packet->payload == vector<byte>{byte{0}, byte{0}},
        "Evidence must retain both candidate and original response bytes.");

    m1tmc::test::run_until(fixture.context, [&] {
        const bool completed = fixture.runner.snapshot().cases[0].responses.status == PacketCampaignWindowStatus::Completed;
        require(completed || fixture.sent.size() == 1, "Another case must wait until the response window closes.");
        return completed;
    }, "The first response window must complete before the deadline.");
    m1tmc::test::run_until(fixture.context, [&] { return fixture.sent.size() >= 2; }, "The second case must be queued after the first response window.");

    require(fixture.sent.size() == 2, "The next case must run after the completed window.");

    fixture.observe(inventory);
    fixture.written(102);
    fixture.observe(response("window_items", {byte{0}, byte{1}, byte{0}, byte{0}}, 202));
    m1tmc::test::run_until(fixture.context, [&] { return fixture.runner.snapshot().status == PacketCampaignStatus::Completed; },
        "The final response window must complete before the deadline.");
    result = fixture.runner.snapshot();

    require(
        result.status == PacketCampaignStatus::Completed && result.cases[0].responses.observed_packets == 1 && result.cases[1].responses.observed_packets == 1,
        "Windows must remain separate across case boundaries and include the last case.");
    require(
        result.cases[0].responses.status == PacketCampaignWindowStatus::Completed && result.cases[1].responses.status == PacketCampaignWindowStatus::Completed,
        "Completed windows must be retained independently of write status.");
}

void test_quiet_stopped_and_closed_windows() {
    Fixture quiet;
    quiet.start(5, 1);
    quiet.written();
    m1tmc::test::run_until(quiet.context, [&] { return quiet.runner.snapshot().status == PacketCampaignStatus::Completed; },
        "The quiet response window must finish before the deadline.");
    const auto result = quiet.runner.snapshot();

    require(result.status == PacketCampaignStatus::Completed && result.cases[0].responses.observed_packets == 0 &&
            m1tmc::describe_campaign_responses(result.cases[0].responses).contains("No server packets observed"),
        "Quiet windows must report missing observations without inventing an outcome.");

    Fixture stopped;
    stopped.start(100);
    stopped.written();
    stopped.observe(response("set_player_inventory", {byte{1}, byte{0}}));
    stopped.runner.stop();
    stopped.context.poll();

    require(stopped.sent.size() == 1 && stopped.runner.snapshot().cases[0].responses.status == PacketCampaignWindowStatus::Interrupted,
        "Stop during observation must keep evidence and prevent later cases.");

    Fixture closed;
    closed.start(100);
    closed.written();
    closed.runner.closed_observer()(1);

    require(closed.runner.snapshot().status == PacketCampaignStatus::Failed && closed.runner.snapshot().session_closed &&
            closed.runner.snapshot().cases[0].responses.session_closed,
        "Closure during the window must be recorded as transport evidence for that window.");

    Fixture later;
    later.start(5, 1);
    later.written();
    m1tmc::test::run_until(later.context, [&] { return later.runner.snapshot().status == PacketCampaignStatus::Completed; },
        "The response window must complete before a later session closure.");
    later.runner.closed_observer()(1);

    require(later.runner.snapshot().status == PacketCampaignStatus::Completed && later.runner.snapshot().session_closed &&
            !later.runner.snapshot().cases[0].responses.session_closed,
        "Later closure must stay separate from an already completed observation window.");
}

void test_disconnect_and_retention() {
    Fixture disconnect;
    disconnect.start(100);
    disconnect.written();
    disconnect.observe(response("kick_disconnect", {byte{8}, byte{0}, byte{3}, byte{'b'}, byte{'y'}, byte{'e'}}));
    disconnect.context.poll();

    require(disconnect.runner.snapshot().status == PacketCampaignStatus::Failed && disconnect.sent.size() == 1 &&
            disconnect.runner.snapshot().cases[0].responses.disconnect_packets == 1,
        "A server disconnect packet must preserve evidence and cancel future sends.");

    Fixture bounded;
    bounded.start(500, 1);
    bounded.written();
    for (uint64_t index = 0; index < 40; ++index) {
        auto event = response("position", vector<byte>(6000, byte{0}), 201 + index);
        event.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
        bounded.observe(event);
    }
    auto result = bounded.runner.snapshot();
    const auto& observed = result.cases[0].responses;

    require(observed.observed_packets == 40 && observed.player_corrections == 40 && observed.omitted_packets == 8 && observed.packets.size() == 32,
        "Retention limits must not silently lose observed packet counts or packet-type summaries.");
    require(observed.retained_bytes == m1tmc::MAXIMUM_CAMPAIGN_RESPONSE_BYTES &&
            observed.packets[0].packet.payload.size() == m1tmc::MAXIMUM_CAMPAIGN_RESPONSE_PAYLOAD && observed.packets[0].payload_truncated &&
            observed.packets[0].validation_failed && observed.packets.back().packet.payload.empty(),
        "Byte retention must be bounded and incomplete evidence clearly marked.");

    bounded.observe(response("kick_disconnect", {byte{0}}, 300));

    require(bounded.runner.snapshot().status == PacketCampaignStatus::Failed && bounded.runner.snapshot().cases[0].responses.disconnect_packets == 1,
        "A disconnect must remain detectable after evidence retention fills up.");
}

void test_export(const path& directory) {
    Fixture fixture;
    fixture.start(100, 1);
    fixture.written();
    fixture.observe(response("set_slot", {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}}));
    fixture.runner.stop();
    const auto snapshot = fixture.runner.snapshot();
    const auto saved = serialize_packet_campaign_evidence(snapshot);

    require(saved.has_value(), "An interrupted run with observed packets must be exportable.");

    const auto document = json::parse(*saved);

    require(document["schema_version"] == 1 && document["causal_attribution"] == false && document["minecraft_acceptance_confirmed"] == false &&
            document["capture_session_id"] == "capture-session-fixture",
        "Export must record its evidence scope and stable capture session explicitly.");
    require(document["cases"][0]["candidate_payload_hex"] == "0000" && document["cases"][0]["send_sequence"] == 101 &&
            document["cases"][0]["responses"]["packets"][0]["retained_payload_hex"] == "0001000500",
        "Export must retain replayable candidate bytes, actual response bytes and capture sequence references.");

    const auto file = directory / "evidence.json";

    require(save_packet_campaign_evidence(file, snapshot).has_value() && !save_packet_campaign_evidence(file, snapshot),
        "Evidence export must create a file without overwriting an existing one.");

    const auto reopened = load_packet_campaign_evidence(file);

    require(reopened && serialize_packet_campaign_evidence(*reopened) == saved,
        "Evidence from an interrupted live runner must reopen without losing observation timing or write status.");

    ifstream input(file);
    json read;
    input >> read;

    require(read == document, "File export must preserve the complete serialized snapshot.");

    auto invalid = snapshot;
    ++invalid.cases[0].responses.retained_bytes;

    require(!serialize_packet_campaign_evidence(invalid), "Inconsistent byte-retention claims must not be exported.");
    require(!save_packet_campaign_evidence(directory / "missing" / "evidence.json", snapshot), "Unwritable destinations must fail without claiming a save.");

    auto invalid_path = (directory / "embedded-null.json").native();
    invalid_path.push_back(path::value_type{});
    invalid_path += path("suffix").native();

    require(!save_packet_campaign_evidence(path(invalid_path), snapshot) && !exists(directory / "embedded-null.json"),
        "Evidence paths containing embedded nulls must be rejected without creating a file at the truncated path.");
}

#ifdef M1TMC_TEST_TUI
bool contains(const vector<string>& screen, string_view value) {
    return std::any_of(screen.begin(), screen.end(), [value](const string& line) { return line.contains(value); });
}

void type(TuiMutations& ui, string_view text) {
    for (unsigned char value : text) {
        ui.key(value);
    }
}

void test_tui(const path& directory) {
    Fixture fixture;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto&) -> expected<PacketMutationBatch, string> {
        return fixture.batch;
    };
    access.run = [&](uint64_t session, string_view, const PacketCampaignOptions& options) {
        return fixture.runner.start(session, fixture.batch, options);
    };
    access.stop = [&](uint64_t) {
        return fixture.runner.stop();
    };
    access.campaign = [&] {
        return fixture.runner.snapshot();
    };
    TuiMutations ui(move(access));
    const auto& source = fixture.batch.source;
    ui.open(1, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    ui.key('g');
    ui.key('\r');
    ui.key('R');

    require(contains(render_test_page(ui.render(24, 80), 80, 24), "500"), "The run dialog must offer an explicit response window.");

    ui.key(21);
    type(ui, "1 2 0 1000");
    ui.key('\r');
    ui.key('\r');
    m1tmc::test::run_until(fixture.context, [&] { return !fixture.sent.empty(); }, "The TUI campaign must queue its first packet before confirmation.");
    fixture.written();
    fixture.observe(response("set_slot", {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}}));
    ui.key('v');
    auto screen = render_test_page(ui.render(30, 160), 160, 30);

    require(contains(screen, "Subsequent traffic") && contains(screen, "#201") && contains(screen, "set_slot"),
        "The response view must show original server packet identities for the selected case.");

    ui.key('r');

    require(!ui.input_active() && contains(render_test_page(ui.render(30, 160), 160, 30), "return to cases"),
        "A response selection must not accidentally become a campaign send selection.");

    ui.key('u');

    require(contains(render_test_page(ui.render(30, 160), 160, 30), "Bytes | Read-only snapshot |"),
        "Complete response evidence must open the existing read-only inspector.");

    ui.key('u');
    fixture.observe(response("position", vector<byte>(6000, byte{0}), 202));
    ui.key('j');
    ui.key('u');

    require(contains(render_test_page(ui.render(30, 160), 160, 30), "payload is incomplete"),
        "Truncated evidence must not masquerade as a complete inspectable packet.");

    ui.key('E');
    ui.key(21);
    type(ui, (directory / "tui-evidence.json").string());
    ui.key('\r');

    require(exists(directory / "tui-evidence.json"), "The TUI must save current-run evidence through its explicit file dialog.");

    const auto page = ui.render(24, 80);
    screen = render_test_page(page, 80, 24);

    require(contains(screen, "Esc repeater") && std::ranges::any_of(page.actions, [](const auto& action) { return action.key == 'E' && action.enabled; }),
        "The evidence action and exit control must remain available in a minimum-size terminal.");

    for (const auto& line : screen) {
        require(screen_width(line) <= 79 && line.find('\x1b') == string::npos, "Response view must fit without terminal control injection.");
    }
    ui.key('x');

    require(fixture.runner.snapshot().status == PacketCampaignStatus::Stopped, "The response view must preserve campaign cancellation controls.");
}
#endif

}

int main() {
    return m1tmc::test::run([&] {
        const auto directory = temp_directory_path() / ("m1tmc-analysis-tests-" + std::to_string(steady_clock::now().time_since_epoch().count()));
        create_directory(directory);
        try {
            test_window_settings();
            test_observation_boundaries();
            test_quiet_stopped_and_closed_windows();
            test_disconnect_and_retention();
            test_export(directory);
    #ifdef M1TMC_TEST_TUI
            test_tui(directory);
    #endif
        } catch (...) {
            remove_all(directory);
            throw;
        }
        remove_all(directory);
        cout << "Packet campaign analysis tests passed.\n";
        return 0;
    });
}
