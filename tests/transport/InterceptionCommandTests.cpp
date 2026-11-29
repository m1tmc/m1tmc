// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"

#include <cstdint>
#include <optional>

namespace {

using m1tmc::InterceptionAction;
using m1tmc::InterceptionCommand;
using m1tmc::InterceptionSnapshot;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using m1tmc::test::proxy::S2C;
using std::byte;
using std::vector;
using std::chrono::milliseconds;

InterceptionCommand release(const InterceptionSnapshot& hold, InterceptionAction action, vector<byte> payload = {}) {
    InterceptionCommand command{action};
    command.sequence = hold.held->sequence;
    command.expected_revision = hold.edit_revision;
    command.payload = std::move(payload);

    return command;
}

void check_atomic_forward_and_guards() {
    Fixture fixture;
    fixture.enter_play();

    const auto slot = play_packet_identifier(772, C2S, "held_item_slot");
    const auto original = framed({slot, {byte{0}, byte{5}}}, COMPRESSION);
    const auto follower = framed({32767, {byte{0x41}}}, COMPRESSION);
    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, slot, 0, 30000});
    fixture.client_packet(joined(original, follower));
    fixture.until([&] { return fixture.server.interception_snapshot(1).frames == 2; });
    const auto held = fixture.server.interception_snapshot(1);
    auto stale = release(held, InterceptionAction::ForwardEdited, {byte{0}, byte{3}});
    ++*stale.expected_revision;
    const auto rejected = fixture.server.interception_command(1, stale);

    require(rejected.contains("changed or expired") && fixture.peer.available() == 0, "A stale revision must not edit or release encrypted traffic.");
    require(fixture.server.interception_snapshot(1).edit_revision == held.edit_revision, "Rejected stale edits must preserve the current working copy.");

    const auto malformed = fixture.server.interception_command(1, release(held, InterceptionAction::ForwardEdited, {byte{0}}));

    require(
        !malformed.contains("queued") &&
        fixture.peer.available() == 0 &&
        fixture.server.interception_snapshot(1).held.has_value(),
        "Malformed atomic edits must leave the packet held without emitting bytes."
    );

    const auto sent = fixture.server.interception_command(1, release(held, InterceptionAction::ForwardEdited, {byte{0}, byte{3}}));

    require(sent.contains("queued"), "A validated atomic forward must queue the edited held frame.");

    fixture.expect_upstream(joined(framed({slot, {byte{0}, byte{3}}}, COMPRESSION), follower));

    fixture.until([&] {
        const auto snapshot = fixture.server.interception_snapshot(1);

        return snapshot.last_write && snapshot.last_write->written;
    });
    const auto done = fixture.server.interception_snapshot(1);

    require(
        !done.held &&
        !done.armed &&
        done.last_decision &&
        done.last_decision->action == "forward_edited",
        "An edited forward must release the head once, preserve followers, disarm and retain its decision."
    );
    require(fixture.server.interception_command(1, release(held, InterceptionAction::ForwardEdited, {byte{0}, byte{2}})).contains("changed or expired"), "Repeating a completed GUI command must not inject an additional packet.");

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, slot, 0, 30000});

    fixture.client_packet(joined(original, follower));
    fixture.until([&] { return fixture.server.interception_snapshot(1).frames == 2; });
    const auto next = fixture.server.interception_snapshot(1);

    require(fixture.server.interception_command(1, release(held, InterceptionAction::Drop)).contains("changed or expired"), "A stale held sequence must not drop a later matching packet.");

    fixture.server.interception_command(1, release(next, InterceptionAction::Drop));

    fixture.expect_upstream(follower);

    require(!fixture.server.interception_snapshot(1).held, "Drop must remove only the held head and preserve the buffered followers.");
}

void check_server_edits_and_timeout() {
    Fixture fixture;
    fixture.enter_play();

    const auto original = framed({32767, {byte{0x41}}}, COMPRESSION);
    fixture.server.interception_command(1, {InterceptionAction::Arm, S2C, 32767, 0, 30000});
    fixture.server_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto held = fixture.server.interception_snapshot(1);
    fixture.server.interception_command(1, release(held, InterceptionAction::ForwardEdited, {byte{0x42}}));

    fixture.expect_client(framed({32767, {byte{0x42}}}, COMPRESSION));

    fixture.server.interception_command(1, {InterceptionAction::Arm, S2C, 32767, 0, 100});

    fixture.server_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto expired = fixture.server.interception_snapshot(1);
    fixture.context.restart();
    fixture.context.run_for(milliseconds(150));
    const auto late = fixture.server.interception_command(1, release(expired, InterceptionAction::ForwardEdited, {byte{0x43}}));

    require(late.contains("changed or expired"), "An edit submitted after the deadline must never become a second packet.");

    fixture.expect_client(original);

    require(fixture.server.interception_snapshot(1).last_decision->action == "timeout_forward", "The automatic timeout must retain the original-forward decision.");

    fixture.server.interception_command(1, {InterceptionAction::Arm, S2C, 32767, 0, 30000});
    fixture.server_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto disabled = fixture.server.interception_snapshot(1);
    fixture.server.interception_command(1, release(disabled, InterceptionAction::Edit, {byte{0x44}}));
    const auto edited = fixture.server.interception_snapshot(1);
    fixture.server.interception_command(1, release(edited, InterceptionAction::Disable));

    fixture.expect_client(original);

    require(!fixture.server.interception_snapshot(1).armed, "Disable must forward the original even when the held packet has a working edit.");
}

void check_selective_release_with_network_delay() {
    Fixture fixture;
    fixture.enter_play();

    const auto session = fixture.server.session_snapshots().front();
    const auto set_delay = [&](std::uint64_t delay_ms) {
        require(fixture.server.set_network_delay(session, std::nullopt, delay_ms, [] { return true; }).has_value(), "The clientbound delay must configure.");
    };
    set_delay(10'000);

    constexpr auto identifier = 32767;
    InterceptionCommand arm{InterceptionAction::Arm, S2C, identifier};
    arm.hold_mode = m1tmc::InterceptionHoldMode::UntilReleased;
    arm.policy = m1tmc::InterceptionPolicy::SelectedOnly;
    fixture.server.interception_command(1, arm);

    const auto original = framed({identifier, {byte{0x41}}}, COMPRESSION);
    const auto follower = framed({identifier, {byte{0x42}}}, COMPRESSION);

    fixture.server_packet(joined(original, follower));
    fixture.until([&] { return fixture.server.session_snapshots().front().delayed_writes == 1; });
    const auto held = fixture.server.interception_snapshot(1);

    require(held.frames == 1 && held.held && held.held->packet.payload == vector<byte>{byte{0x41}} && fixture.client.available() == 0,
        "Only the selected head must be held while its follower waits in the write queue.");

    const auto command = release(held, InterceptionAction::ForwardEdited, {byte{0x43}});

    require(fixture.server.interception_command(1, command).contains("queued"), "The edited release must join the delayed queue.");

    const auto released = fixture.server.interception_snapshot(1);

    require(!released.held && !released.last_write && fixture.server.session_snapshots().front().delayed_writes == 2 && fixture.client.available() == 0,
        "Releasing a hold must queue its bytes behind the follower and leave delivery pending.");

    set_delay(0);

    const auto edited = framed({identifier, {byte{0x43}}}, COMPRESSION);

    fixture.expect_client(joined(follower, edited));

    fixture.until([&] { return fixture.server.interception_snapshot(1).last_write.has_value(); });
    const auto delivery = *fixture.server.interception_snapshot(1).last_write;

    require(delivery.written && delivery.held_sequence == command.sequence, "Delivery must retain the released hold's identity.");

    fixture.server_packet(original);

    fixture.expect_client(original);
}

}

int main() {
    check_atomic_forward_and_guards();

    check_server_edits_and_timeout();
    check_selective_release_with_network_delay();
}
