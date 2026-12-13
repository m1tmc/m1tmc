// SPDX-License-Identifier: MPL-2.0

#include "PacketCampaignTestSupport.hpp"
#include "control/PacketCampaign.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#ifdef M1TMC_TEST_TUI
#include "ui/TuiTestSupport.hpp"
#include "ui/workspaces/TuiMutations.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <iostream>
#include <utility>

namespace {

using m1tmc::test::campaigns::slot_mutation_source;

#ifdef M1TMC_TEST_TUI
using m1tmc::MutationWorkspaceAccess;
using m1tmc::PacketDraft;
using m1tmc::TuiMutations;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;
using m1tmc::test::contains_line;
using m1tmc::test::type_keys;
#endif

using boost::asio::io_context;
using m1tmc::generate_packet_mutations;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::MinecraftPacket;
using m1tmc::PacketCampaignCaseStatus;
using m1tmc::PacketCampaignOptions;
using m1tmc::PacketCampaignRunner;
using m1tmc::PacketCampaignStatus;
using m1tmc::PacketDirection;
using m1tmc::PacketMutationBatch;
using m1tmc::parse_packet_campaign_options;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::test::require;
using std::byte;
using std::cout;
using std::expected;
using std::function;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

PacketMutationBatch generated(string_view specification = "field slotId 0,9,1,2") {
    const auto source = slot_mutation_source();
    const auto recipe = parse_packet_mutation_recipe(specification);

    require(recipe.has_value(), "Campaign fixture recipe must parse.");

    const auto batch = generate_packet_mutations(source, *recipe);

    require(batch.has_value(), "Campaign fixture must generate.");

    return *batch;
}

struct CampaignFixture {
    io_context context;
    optional<SessionSnapshot> session = SessionSnapshot{1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true};
    PacketMutationBatch batch = generated();
    vector<MinecraftPacket> packets;
    vector<steady_clock::time_point> send_times;
    string send_error;
    PacketCampaignRunner runner;

    CampaignFixture()
        : runner(
              context,
              [this](uint64_t number, const MinecraftPacket& packet, PacketDirection direction, uint64_t source) -> expected<uint64_t, string> {
                  require(
                      number == 1 &&
                      direction == PacketDirection::ClientToServer &&
                      source == 81,
                      "Sends must keep the selected session, direction and source identity."
                  );

                  if (!send_error.empty()) {
                      return unexpected(send_error);
                  }

                  packets.push_back(packet);
                  send_times.push_back(steady_clock::now());

                  return 100 + packets.size();
              },
              [this](uint64_t) {
                  return session;
              }) {}

    void dispatch_case() {
        const auto previous = packets.size();

        m1tmc::test::run_until(context, [&] {
            return packets.size() > previous || runner.snapshot().status != PacketCampaignStatus::Running;
        }, "The scheduled case must queue a write or stop the campaign before the deadline.");

        context.poll();
    }

    void pump(milliseconds duration = milliseconds(1)) {
        context.restart();
        context.run_for(duration);
    }

    void deliver(uint64_t sequence, bool written = true, uint64_t number = 1, string error = {}) {
        PlayPacketEvent event;
        event.original.context = batch.source.context;
        event.delivery = PlayPacketDelivery{sequence, written, std::move(error)};
        runner.observer()(number, event);
    }

    void start(PacketCampaignOptions options = {1, 4, 0}) {
        const auto result = runner.start(1, batch, options);

        require(result.has_value(), result ? "" : result.error());
    }
};

void test_settings_and_preflight() {
    require(parse_packet_campaign_options("1 64 0").has_value(), "The complete bounded range must support zero extra pacing.");

    const auto single = parse_packet_campaign_options(" 2 2 250\t");

    require(
        single &&
        single->first_case == 2 &&
        single->last_case == 2 &&
        single->delay_ms == 250,
        "Settings must preserve an explicit single-case selection."
    );

    for (string_view text : {
        "",
        "1 2",
        "1 2 3 extra",
        "0 1 0",
        "2 1 0",
        "1 65 0",
        "-1 2 0",
        "+1 2 0",
        "1 2 -1",
        "1 2 10001",
        "1 64 10000",
        "1 2 999999999999999999999",
        "1x 2 0"
    }) {
        require(!parse_packet_campaign_options(text), "Invalid settings must fail before a run starts.");
    }

    require(!parse_packet_campaign_options(string(129, '1')), "Settings input must be bounded.");

    CampaignFixture fixture;

    require(!fixture.runner.start(1, fixture.batch, {1, 5, 0}), "Ranges outside the batch must fail.");
    require(!fixture.runner.start(1, fixture.batch, {1, 4, 0, 0}), "A zero write timeout must fail.");

    auto altered = fixture.batch;
    altered.cases[0].packet->payload[1] = byte{8};

    require(!fixture.runner.start(1, altered, {1, 4, 0}), "Changed candidate bytes must fail regeneration.");

    altered = fixture.batch;
    altered.cases[1].status = m1tmc::PacketMutationStatus::Validated;

    require(!fixture.runner.start(1, altered, {1, 4, 0}), "Rejected cases cannot become sendable through changed status claims.");

    fixture.session->ready = false;

    require(!fixture.runner.start(1, fixture.batch, {1, 4, 0}), "Unavailable injection must fail before scheduling.");

    fixture.session->ready = true;
    fixture.session->protocol = 999;

    require(!fixture.runner.start(1, fixture.batch, {1, 4, 0}), "A different protocol must fail before scheduling.");

    fixture.session.reset();

    require(!fixture.runner.start(1, fixture.batch, {1, 4, 0}), "Closed sessions must fail before scheduling.");

    fixture.pump();

    require(fixture.packets.empty() && fixture.runner.snapshot().run_id == 0, "Failed starts must not create an executable campaign.");

    CampaignFixture rejected;
    rejected.batch = generated("field slotId 9");

    require(!rejected.runner.start(1, rejected.batch, {1, 1, 0}), "An all-rejected selection must not start.");
}

void test_serial_delivery_and_pacing() {
    CampaignFixture fixture;
    fixture.start({1, 4, 20});

    require(fixture.packets.empty(), "Starting must schedule work without synchronous sends.");

    fixture.batch.cases[0].packet->payload[1] = byte{8};
    fixture.dispatch_case();

    require(fixture.packets.size() == 1 && fixture.packets[0].payload[1] == byte{0}, "The runner must own the selected packet snapshot.");

    fixture.pump(milliseconds(25));

    require(fixture.packets.size() == 1, "Elapsed pacing must not send another case before write confirmation.");

    fixture.deliver(101, true, 2);
    fixture.deliver(999);

    require(fixture.runner.snapshot().cases[0].status == PacketCampaignCaseStatus::Queued, "Other sessions and unrelated receipts must not complete a case.");

    const auto confirmed = steady_clock::now();
    fixture.deliver(101);
    fixture.deliver(101);
    fixture.pump(milliseconds(5));

    require(fixture.packets.size() == 1, "The delay must begin after confirmation and duplicate receipts must not advance twice.");

    m1tmc::test::run_until(fixture.context, [&] {
        return fixture.packets.size() >= 2;
    },
        "The paced second case must be queued before the deadline.");

    require(fixture.packets.size() == 2 && fixture.send_times[1] - confirmed >= milliseconds(20), "The next send must respect post-write pacing.");
    require(fixture.packets[1].payload[1] == byte{1}, "Rejected cases must be skipped without changing case order.");

    fixture.deliver(102);
    m1tmc::test::run_until(fixture.context, [&] {
        return fixture.packets.size() >= 3;
    },
        "The unchanged baseline must be queued before the deadline.");

    require(fixture.packets.size() == 3 && fixture.packets[2].payload[1] == byte{2}, "An explicitly selected unchanged baseline must remain sendable.");

    fixture.deliver(103);
    const auto result = fixture.runner.snapshot();

    require(result.status == PacketCampaignStatus::Completed && result.cases.size() == 4, "Completion must retain every selected case.");
    require(
        result.cases[0].status == PacketCampaignCaseStatus::Written &&
        result.cases[1].status == PacketCampaignCaseStatus::Skipped &&
        result.cases[2].status == PacketCampaignCaseStatus::Written &&
        result.cases[3].status == PacketCampaignCaseStatus::Written,
        "Results must distinguish skipped candidates from confirmed socket writes."
    );
}

void test_stop_and_restart() {
    CampaignFixture before_send;
    before_send.start();
    before_send.runner.stop();
    before_send.start({3, 3, 0});
    before_send.dispatch_case();

    require(before_send.packets.size() == 1 && before_send.packets[0].payload[1] == byte{1}, "Cancelled callbacks must not send cases from the previous run.");

    before_send.deliver(101);

    require(before_send.runner.snapshot().run_id == 2, "New runs must have distinct local identities.");

    CampaignFixture queued;
    queued.start();
    queued.dispatch_case();
    queued.runner.stop();

    require(queued.runner.snapshot().status == PacketCampaignStatus::Stopping, "An outstanding write must remain visible after stop.");
    require(!queued.runner.start(1, queued.batch, {1, 1, 0}), "A queued write must block a new campaign.");

    queued.deliver(101);
    queued.pump();
    const auto stopped = queued.runner.snapshot();

    require(stopped.status == PacketCampaignStatus::Stopped && queued.packets.size() == 1, "Stop must prevent every future send.");
    require(stopped.cases[0].status == PacketCampaignCaseStatus::Written && stopped.cases[2].status == PacketCampaignCaseStatus::Cancelled, "Stop must preserve the actual outcome of the already queued write.");

    CampaignFixture paced;
    paced.start({1, 4, 20});
    paced.dispatch_case();
    paced.deliver(101);
    paced.runner.stop();
    paced.pump(milliseconds(25));

    require(paced.packets.size() == 1 && paced.runner.snapshot().status == PacketCampaignStatus::Stopped, "Stop during pacing must cancel the pending timer.");
}

void test_failures_and_session_closure() {
    CampaignFixture rejected;
    rejected.send_error = "Queue is full.";
    rejected.start();
    rejected.dispatch_case();

    require(rejected.runner.snapshot().status == PacketCampaignStatus::Failed && rejected.packets.empty(), "Rejected queue operations must stop the campaign.");

    CampaignFixture failed;
    failed.start();
    failed.dispatch_case();
    failed.deliver(101, false, 1, string(1000, 'x'));
    failed.pump();

    require(
        failed.runner.snapshot().status == PacketCampaignStatus::Failed &&
        failed.packets.size() == 1 &&
        failed.runner.snapshot().cases[0].error.size() == 512,
        "Write failures must stop future cases and bound error retention."
    );

    CampaignFixture closed;
    closed.start();
    closed.runner.closed_observer()(2);
    closed.runner.closed_observer()(1);
    closed.pump();

    require(closed.packets.empty() && closed.runner.snapshot().status == PacketCampaignStatus::Failed, "Closing the selected session must cancel an initial scheduled send.");

    CampaignFixture pending;
    pending.start();
    pending.dispatch_case();
    pending.runner.closed_observer()(1);

    require(pending.runner.snapshot().cases[0].status == PacketCampaignCaseStatus::Failed, "Session closure must resolve an unconfirmed write without claiming success.");

    CampaignFixture changed;
    changed.start({1, 4, 1});
    m1tmc::test::run_until(changed.context, [&] {
        return changed.packets.size() == 1;
    },
        "The context-change fixture must first queue its initial write.");
    changed.deliver(101);
    changed.session->state = ProtocolState::Configuration;
    m1tmc::test::run_until(changed.context, [&] {
        return changed.runner.snapshot().status != PacketCampaignStatus::Running;
    },
        "The next scheduled case must recheck the changed session before the deadline.");

    require(changed.packets.size() == 1 && changed.runner.snapshot().status == PacketCampaignStatus::Failed, "Each new case must recheck the original session context.");
}

void test_unconfirmed_write() {
    CampaignFixture fixture;
    fixture.start({1, 4, 0, 5});
    m1tmc::test::run_until(fixture.context, [&] {
        return !fixture.packets.empty();
    },
        "The unconfirmed-write fixture must queue its initial packet.");

    require(fixture.packets.size() == 1 && fixture.runner.snapshot().cases[0].status == PacketCampaignCaseStatus::Queued, "Exactly one packet must await confirmation before the write timeout is processed.");

    m1tmc::test::run_until(fixture.context, [&] {
        return fixture.runner.snapshot().status == PacketCampaignStatus::Failed;
    },
        "The queued packet must reach its write-confirmation timeout.");
    auto result = fixture.runner.snapshot();

    require(
        result.status == PacketCampaignStatus::Failed &&
        result.cases[0].status == PacketCampaignCaseStatus::Unconfirmed &&
        fixture.packets.size() == 1,
        "Missing confirmation must not become a successful delivery or advance the campaign."
    );
    require(!fixture.runner.start(1, fixture.batch, {1, 1, 0}), "A timed-out write must remain outstanding until delivery or closure.");

    fixture.deliver(101);
    result = fixture.runner.snapshot();

    require(result.status == PacketCampaignStatus::Failed && result.cases[0].status == PacketCampaignCaseStatus::Written, "A late confirmation may update evidence but must not restart a failed campaign.");

    fixture.pump();

    require(fixture.packets.size() == 1, "Late confirmations must never send cancelled cases.");
    require(fixture.runner.start(1, fixture.batch, {3, 3, 0}).has_value(), "A resolved write must allow a subsequent explicit run.");

    fixture.runner.stop();
    CampaignFixture stopped;
    stopped.start({1, 4, 0, 100});
    m1tmc::test::run_until(stopped.context, [&] {
        return !stopped.packets.empty();
    },
        "The stop fixture must queue its initial packet.");

    require(stopped.packets.size() == 1 && stopped.runner.snapshot().cases[0].status == PacketCampaignCaseStatus::Queued, "Stop must be tested with exactly one write still awaiting confirmation.");

    stopped.runner.stop();

    require(stopped.runner.snapshot().status == PacketCampaignStatus::Stopping, "Stop must retain the queued write until its outcome resolves.");

    m1tmc::test::run_until(stopped.context, [&] {
        return stopped.runner.snapshot().status == PacketCampaignStatus::Failed;
    },
        "The stopped campaign must retain and reach its original write-confirmation timeout.");

    require(
        stopped.runner.snapshot().status == PacketCampaignStatus::Failed &&
        stopped.runner.snapshot().cases[0].status == PacketCampaignCaseStatus::Unconfirmed &&
        stopped.packets.size() == 1,
        "Stopping must preserve the queued packet's original write confirmation deadline."
    );
}

void test_destroy_pending_runner() {
    io_context context;
    size_t sends = 0;
    function<void(uint64_t, const PlayPacketEvent&)> observe;
    function<void(uint64_t)> closed;
    {
        PacketCampaignRunner runner(
            context,
            [&](auto, const auto&, auto, auto) -> expected<uint64_t, string> {
                ++sends;

                return 1;
            },
            [](uint64_t number) -> optional<SessionSnapshot> {
                return SessionSnapshot{number, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true};
            });

        require(runner.start(1, generated(), {1, 4, 0}).has_value(), "Lifetime fixture must schedule.");

        observe = runner.observer();
        closed = runner.closed_observer();
    }

    observe(1, {});
    closed(1);
    context.run();

    require(sends == 0, "Destroyed runners and retained observers must not call stale send functions.");
}

void test_restart_from_send_callback() {
    io_context context;
    const auto batch = generated();
    PacketCampaignRunner* current = nullptr;
    size_t calls = 0;
    PacketCampaignRunner runner(
        context,
        [&](uint64_t number, const MinecraftPacket&, PacketDirection, uint64_t) -> expected<uint64_t, string> {
            ++calls;

            if (number == 1) {
                current->closed_observer()(1);

                require(current->start(2, batch, {3, 3, 0}).has_value(), "A callback may explicitly start on a different ready session after closure.");

                return unexpected("Original session closed during enqueue.");
            }

            return 102;
        },
        [](uint64_t number) -> optional<SessionSnapshot> {
            return SessionSnapshot{number, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true};
        });
    current = &runner;

    require(runner.start(1, batch, {1, 4, 0}).has_value(), "Callback fixture must start.");

    context.run_for(milliseconds(5));
    const auto result = runner.snapshot();

    require(
        calls == 2 &&
        result.session == 2 &&
        result.run_id == 2 &&
        result.cases[0].send_sequence == 102,
        "An old enqueue result must not overwrite a new run or access its retired cases."
    );

    PlayPacketEvent event;
    event.delivery = PlayPacketDelivery{102, true, {}};
    runner.observer()(2, event);

    require(runner.snapshot().status == PacketCampaignStatus::Completed, "The replacement run must remain completable.");
}

#ifdef M1TMC_TEST_TUI
void test_tui_run_controls() {
    CampaignFixture fixture;
    size_t runs = 0;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto&) -> expected<PacketMutationBatch, string> {
        return fixture.batch;
    };
    access.run = [&](uint64_t session, string_view batch, const PacketCampaignOptions& options) {
        require(session == 1 && batch == fixture.batch.id, "TUI must run the displayed session and batch.");

        ++runs;

        return fixture.runner.start(session, fixture.batch, options);
    };
    access.stop = [&](uint64_t) {
        return fixture.runner.stop();
    };
    access.campaign = [&] {
        return fixture.runner.snapshot();
    };
    TuiMutations ui(std::move(access));
    const auto& source = fixture.batch.source;
    ui.open(1, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    ui.key('g');
    ui.key('\r');
    ui.key('R');
    ui.key(21);

    for (unsigned char value : string("1 4 0\r")) {
        ui.paste(value);
    }

    require(runs == 0 && contains_line(render_test_page(ui.render(24, 80), 80, 24), "Enter reviews selected cases"), "Pasted input must not start a campaign and the dialog must describe its review action.");

    ui.key(27);

    require(runs == 0 && !ui.input_active(), "Esc in the run dialog must cancel without sending.");

    ui.key('R');
    ui.key(21);
    type_keys(ui, "1 4 0");
    ui.key('\r');

    require(runs == 0, "Reviewing advanced options must not start the campaign.");

    ui.key('\r');
    fixture.dispatch_case();

    require(
        runs == 1 &&
        fixture.packets.size() == 1 &&
        contains_line(render_test_page(ui.render(30, 160), 160, 30), "queued"),
        "An explicit Enter must start the selected campaign and show its pending write."
    );

    fixture.deliver(101);
    fixture.dispatch_case();
    ui.key('x');
    fixture.deliver(102);

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "stopped") && contains_line(render_test_page(ui.render(30, 160), 160, 30), "Socket writes: 2"), "Stop must keep per-case write progress visible.");

    ui.key('R');
    ui.key('\r');
    ui.key('\r');
    ui.close();
    fixture.pump();

    require(fixture.packets.size() == 2, "Leaving the mutation view must cancel future cases before the initial send.");

    ui.open(1, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    ui.key('g');
    ui.key('\r');
    const auto page = ui.render(24, 80);
    const auto screen = render_test_page(page, 80, 24);

    require(
        contains_line(screen, "Esc repeater") &&
        std::ranges::any_of(page.actions, [](const auto& action) {
            return action.key == 'r' && action.enabled;
        }),
        "The run action and exit control must remain available in a minimum-size terminal."
    );

    for (const auto& line : screen) {
        require(screen_width(line) <= 79 && line.find('\x1b') == string::npos, "Campaign view must fit without terminal control injection.");
    }

    ui.key('r');

    require(ui.input_active() && contains_line(render_test_page(ui.render(30, 160), 160, 30), "Run experiment | settings"), "The common run action must expose structured settings rather than a positional command.");

    ui.key('c');

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "Confirm experiment"), "Review must require a separate explicit confirmation.");

    ui.key(27);

    require(fixture.packets.size() == 2, "Cancelling common run confirmation must not queue a packet.");

    ui.key('c');
    fixture.session.reset();
    ui.key('\r');

    require(fixture.packets.size() == 2 && contains_line(render_test_page(ui.render(30, 160), 160, 30), "no longer active"), "A session lost after review must reject confirmation without sending stale variants.");
}
#endif

void test_binding_and_revocable_approval() {
    CampaignFixture cancelled;
    auto approval = std::make_shared<std::atomic<bool>>(false);

    require(!cancelled.runner.start(1, cancelled.batch, {1, 4, 0}, approval), "Revoked approval must reject a campaign before accepting a run identity.");

    approval->store(true);

    require(cancelled.runner.start(1, cancelled.batch, {1, 4, 0}, approval).has_value(), "An approved deterministic campaign must remain schedulable.");

    approval->store(false);
    cancelled.dispatch_case();

    require(cancelled.packets.empty() && cancelled.runner.snapshot().status == PacketCampaignStatus::Stopped, "Revocation before the first scheduled send must stop all future cases without emitting traffic.");

    for (const bool change_identity : {false, true}) {
        CampaignFixture changed;
        changed.session->identity = "approved-session";
        changed.session->protocol_generation = 7;
        changed.start({1, 4, 0});

        require(changed.runner.snapshot().capture_session_id == "approved-session", "Campaign evidence must retain the accepted session identity before any event arrives.");

        if (change_identity) {
            changed.session->identity = "another-session";
        } else {
            ++changed.session->protocol_generation;
        }

        changed.dispatch_case();

        require(changed.packets.empty() && changed.runner.snapshot().status == PacketCampaignStatus::Failed, "A reused numeric session or changed protocol generation must never authorize a scheduled send.");
    }

    CampaignFixture pending;
    pending.session->identity = "approved-session";
    pending.session->protocol_generation = 7;
    auto permission = std::make_shared<std::atomic<bool>>(true);

    require(pending.runner.start(1, pending.batch, {1, 4, 0}, permission).has_value(), "An approved run must start with immutable packet cases.");

    pending.dispatch_case();
    permission->store(false);
    PlayPacketEvent delivery;
    delivery.session_id = "approved-session";
    delivery.protocol_generation = 7;
    delivery.original.context = pending.batch.source.context;
    delivery.delivery = PlayPacketDelivery{101, true, {}, {}};
    pending.runner.observer()(1, delivery);
    pending.pump();

    require(
        pending.runner.snapshot().status == PacketCampaignStatus::Stopped &&
        pending.runner.snapshot().cases.front().status == PacketCampaignCaseStatus::Written &&
        pending.packets.size() == 1,
        "Approval revocation must retain an already queued write's actual confirmation while cancelling future sends."
    );

    CampaignFixture unrelated;
    unrelated.session->identity = "approved-session";
    unrelated.session->protocol_generation = 7;
    unrelated.start({1, 4, 0});
    unrelated.dispatch_case();
    delivery.session_id = "unrelated-session";
    unrelated.runner.observer()(1, delivery);
    const auto uncertain = unrelated.runner.snapshot();

    require(
        uncertain.status == PacketCampaignStatus::Failed &&
        uncertain.cases.front().status == PacketCampaignCaseStatus::Unconfirmed &&
        uncertain.cases.front().responses.packets.empty(),
        "Unrelated delivery evidence must not confirm a queued case or become a response association."
    );
    require(!unrelated.runner.start(1, unrelated.batch, {1, 4, 0}), "An uncertain queued write must still block a second campaign.");

    unrelated.runner.closed_observer()(1);

    require(unrelated.runner.snapshot().session_closed, "Closing the bound session must retain final campaign evidence.");
}

}

int main() {
    return m1tmc::test::run([&] {
        test_settings_and_preflight();
        test_serial_delivery_and_pacing();
        test_stop_and_restart();
        test_failures_and_session_closure();
        test_unconfirmed_write();
        test_destroy_pending_runner();
        test_restart_from_send_callback();
        test_binding_and_revocable_approval();
#ifdef M1TMC_TEST_TUI
        test_tui_run_controls();
#endif
        cout << "Packet campaign tests passed.\n";

        return 0;
    });
}
