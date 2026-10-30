// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"

namespace {

using m1tmc::PacketHistoryEntry;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::S2C;
using std::byte;
using std::uint64_t;
using std::vector;

void test_one_shot_draft_sending() {
    Fixture fixture;
    fixture.enter_play();
    const auto slot = play_packet_identifier(772, C2S, "held_item_slot");
    const auto history = fixture.server.history_snapshot(fixture.session_number, {.direction = C2S, .identifier = slot});

    require(!history.entries.empty(), "The encrypted fixture must retain the source packet.");

    const PacketHistoryEntry source = history.entries.front();
    const auto sent = fixture.server.send_packet_draft(fixture.session_number, source, {byte{0}, byte{3}});

    require(sent.has_value(), "A validated draft must be queued in its original direction.");

    fixture.expect_upstream(framed({slot, {byte{0}, byte{3}}}, COMPRESSION));
    fixture.until([&] {
        const auto status = fixture.server.draft_snapshot(fixture.session_number);
        return !status.sends.empty() && status.sends.back().written.has_value();
    });
    const auto completed = fixture.server.draft_snapshot(fixture.session_number);

    require(completed.drafts.empty() && completed.sends.back().sequence == *sent && completed.sends.back().written == true,
        "One-shot sending must release its temporary draft and retain the actual socket write result.");
    require(source.packet.payload == vector{byte{0}, byte{5}}, "Editing a draft must preserve the observed packet snapshot.");
    require(!fixture.server.send_packet_draft(fixture.session_number, source, {byte{0}}), "Known malformed edits must be rejected before queueing.");
    require(fixture.server.draft_snapshot(fixture.session_number).drafts.empty(), "Validation failure must not leak a temporary draft.");

    for (unsigned index = 0; index < 40; ++index) {
        const auto repeat = fixture.server.send_packet_draft(fixture.session_number, source, {byte{0}, byte{4}});

        require(repeat.has_value(), "Independent explicit sends must not exhaust the draft store.");

        fixture.expect_upstream(framed({slot, {byte{0}, byte{4}}}, COMPRESSION));
    }
    fixture.server_packet(framed({32767, {byte{0x41}}}, COMPRESSION));
    fixture.expect_client(framed({32767, {byte{0x41}}}, COMPRESSION));
    const auto server_history = fixture.server.history_snapshot(fixture.session_number, {.direction = S2C, .identifier = 32767});

    require(!server_history.entries.empty(), "The server-to-client source must remain available.");
    require(fixture.server.send_packet_draft(fixture.session_number, server_history.entries.front(), {byte{0x42}}).has_value(),
        "A server-to-client draft must use the client destination.");

    fixture.expect_client(framed({32767, {byte{0x42}}}, COMPRESSION));
    const auto transition = play_packet_identifier(772, C2S, "configuration_acknowledged");
    auto forbidden = source;
    forbidden.packet = {transition, {}};

    require(
        !fixture.server.send_packet_draft(fixture.session_number, forbidden, {}), "State-transition packets must retain the engine's injection restrictions.");
    require(fixture.server.draft_snapshot(fixture.session_number).drafts.empty(), "Rejected sources must not leave temporary drafts behind.");

    fixture.server.stop();

    require(!fixture.server.send_packet_draft(fixture.session_number, source, source.packet.payload), "Closed sessions must not accept stale packet drafts.");
}

}

int main() {
    test_one_shot_draft_sending();
}
