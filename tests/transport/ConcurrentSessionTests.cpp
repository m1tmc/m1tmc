// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <utility>

namespace {

using m1tmc::DraftAction;
using m1tmc::InterceptionAction;
using m1tmc::InterceptionCommand;
using m1tmc::MinecraftPacket;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using m1tmc::test::proxy::S2C;
using std::byte;
using std::expected;
using std::map;
using std::pair;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;

constexpr MinecraftSharedSecret SECOND_SECRET{byte{21}, byte{22}, byte{23}, byte{24}};
constexpr MinecraftSharedSecret RECONNECT_SECRET{byte{31}, byte{32}, byte{33}, byte{34}};
constexpr std::int32_t OPAQUE_PACKET_IDENTIFIER = 32767;

MinecraftPacket slot_packet(const Fixture& fixture, byte slot) {
    return {play_packet_identifier(fixture.protocol_version, C2S, "held_item_slot"), {byte{0}, slot}};
}

void register_key(const Fixture& fixture) {
    const auto fingerprint = m1tmc::fingerprint_agent_secret(vector<byte>{fixture.ciphertext_byte});

    require(fingerprint && fixture.keys->store({1, *fingerprint, fixture.shared_secret}),
        "Same-PID login keys must coexist before either connection enables encryption.");
}

void arm_hold(Fixture& fixture, PacketDirection direction, std::int32_t identifier) {
    InterceptionCommand command{InterceptionAction::Arm};
    command.direction = direction;
    command.identifier = identifier;
    command.timeout_ms = 1000;

    require(fixture.server.interception_command(fixture.session_number, command).contains("armed"), "A hold must arm only on the selected live connection.");
}

void test_encrypted_connections_and_workspaces_are_isolated() {
    Fixture first;
    Fixture second(first.network, 772, SECOND_SECRET, byte{55});
    register_key(first);
    register_key(second);
    second.enter_play();
    first.enter_play();

    require(!first.keys->purge_expired(), "Out-of-order encrypted logins must consume their own distinct same-PID keys once.");

    vector<pair<uint64_t, PlayPacketEvent>> events;
    first.server.set_packet_observer([&](uint64_t number, const PlayPacketEvent& event) { events.emplace_back(number, event); });
    const auto first_packet = slot_packet(first, byte{3});
    const auto second_packet = slot_packet(second, byte{7});
    const auto first_frame = framed(first_packet, COMPRESSION);
    const auto second_frame = framed(second_packet, COMPRESSION);
    arm_hold(first, C2S, first_packet.identifier);
    first.client_packet(joined(first_frame, first_frame));
    first.until([&] { return first.server.interception_snapshot(first.session_number).frames == 2; });
    second.client_packet(second_frame);
    second.expect_upstream(second_frame);
    const auto held = first.server.interception_snapshot(first.session_number);

    require(held.held && !first.server.interception_snapshot(second.session_number).held,
        "Another connection's traffic must not enter or release the selected hold.");

    const auto first_history = first.server.history_snapshot(first.session_number, {C2S, first_packet.identifier});

    require(!first_history.entries.empty() && first_history.entries.front().packet.payload == first_packet.payload,
        "The first history must contain its own held bytes.");

    const auto second_history = first.server.history_snapshot(second.session_number, {C2S, second_packet.identifier});

    require(!second_history.entries.empty() && second_history.entries.front().packet.payload == second_packet.payload,
        "The second history must preserve its own packet bytes despite matching identifiers.");
    require(first.server.interception_command(first.session_number, {InterceptionAction::Forward, C2S, 0, held.held->sequence}).contains("queued"),
        "Releasing a hold must target its owning connection.");

    first.expect_upstream(joined(first_frame, first_frame));
    const auto source = first.server.packet_snapshot(first.session_number, held.held->sequence);

    require(source.has_value(), "The first connection must retain its held source packet.");

    const auto draft = first.server.create_draft(first.session_number, *source);

    require(
        draft.has_value() && first.server.draft_snapshot(second.session_number).drafts.empty(), "Draft storage must remain local to its selected connection.");
    require(!first.server.send_draft(second.session_number, *draft), "A draft identifier from another connection must not send bytes.");
    require(
        first.server.change_draft(first.session_number, {DraftAction::Edit, *draft, {byte{0}, byte{4}}}).has_value(), "The owning draft must remain editable.");

    const auto injected = first.server.script_send(second.session_number, slot_packet(second, byte{6}), C2S);
    const auto sent_draft = first.server.send_draft(first.session_number, *draft);

    require(injected && sent_draft, "Both connections must be independently writable while their event sequences overlap.");

    second.expect_upstream(framed(slot_packet(second, byte{6}), COMPRESSION));
    first.expect_upstream(framed(slot_packet(first, byte{4}), COMPRESSION));
    const auto first_reply = framed({OPAQUE_PACKET_IDENTIFIER, {byte{11}, byte{12}}}, COMPRESSION);
    const auto second_reply = framed({OPAQUE_PACKET_IDENTIFIER, {byte{21}, byte{22}}}, COMPRESSION);
    first.server_packet(first_reply);
    second.server_packet(second_reply);
    second.expect_client(second_reply);
    first.expect_client(first_reply);
    map<uint64_t, string> identities;
    map<uint64_t, uint64_t> sequences;
    map<uint64_t, size_t> receipts;
    for (const auto& [number, event] : events) {
        if (!identities.contains(number)) {
            identities[number] = event.session_id;
        }

        require(identities[number] == event.session_id && event.sequence > sequences[number],
            "Each connection must retain one capture identity and increasing event sequence across both directions.");

        sequences[number] = event.sequence;
        if (event.delivery) {
            require(event.delivery->written, "Independent injection and release writes must confirm only their own successful delivery.");

            ++receipts[number];
        }
    }

    require(identities.size() == 2 && identities[first.session_number] != identities[second.session_number],
        "Concurrent connections must never share capture identities.");
    require(receipts[first.session_number] == 2 && receipts[second.session_number] == 1,
        "Write receipts must remain bound to the owning release, draft or injection.");

    first.server.stop();
}

void test_closure_leaves_other_replacements_active() {
    Fixture first;
    Fixture second(first.network, 772, SECOND_SECRET, byte{55});
    first.enter_play();
    second.enter_play();
    vector<uint64_t> closed;
    first.server.set_session_closed_observer([&](uint64_t number) { closed.push_back(number); });
    const MinecraftPacket held_packet{OPAQUE_PACKET_IDENTIFIER, {byte{1}}};
    arm_hold(first, S2C, held_packet.identifier);
    first.server_packet(framed(held_packet, COMPRESSION));
    first.until([&] { return first.server.interception_snapshot(first.session_number).held.has_value(); });
    unsigned completions = 0;
    const auto replacement = slot_packet(second, byte{5});

    require(first.server
                .script_replace(second.session_number, replacement, C2S, 1000,
                    [&](expected<uint64_t, string> result) {
                        require(result.has_value(), "Closing another session must not cancel this connection's replacement.");

                        ++completions;
                    })
                .has_value(),
        "A second connection must independently arm a replacement.");

    first.client.close();
    second.until([&] { return first.server.session_snapshots().size() == 1; });

    require(closed == vector<uint64_t>{first.session_number} && completions == 0, "Only the closed connection may lose its pending work.");
    require(!first.server.script_send(first.session_number, slot_packet(first, byte{0}), C2S), "Commands for a retired session must be rejected.");

    second.client_packet(framed(slot_packet(second, byte{0}), COMPRESSION));
    second.expect_upstream(framed(replacement, COMPRESSION));

    require(completions == 1 && second.server.session_snapshots().front().number == second.session_number,
        "The surviving replacement must complete once on its original connection.");

    first.server.stop();
}

void test_mixed_protocols_and_reconnect() {
    Fixture legacy(m1tmc::ProxyMode::AgentIntercept, {}, 47);
    Fixture modern(legacy.network, 772, SECOND_SECRET, byte{55});
    modern.enter_play();
    legacy.enter_play();
    const auto old_frame = framed(slot_packet(legacy, byte{2}), COMPRESSION);
    const auto new_frame = framed(slot_packet(modern, byte{7}), COMPRESSION);
    legacy.client_packet(old_frame);
    modern.client_packet(new_frame);
    modern.expect_upstream(new_frame);
    legacy.expect_upstream(old_frame);
    const auto old_history = legacy.server.history_snapshot(legacy.session_number, {});

    require(!old_history.entries.empty(), "The legacy connection must retain its own packet history.");

    const auto old_source = old_history.entries.front();

    require(old_source.context.protocol_version == 47, "Legacy histories must retain their own protocol layout.");

    legacy.client.close();
    modern.until([&] { return modern.server.session_snapshots().size() == 1; });
    Fixture reconnect(legacy.network, 47, RECONNECT_SECRET, byte{66});
    reconnect.enter_play();

    require(reconnect.session_number > modern.session_number && reconnect.server.draft_snapshot(reconnect.session_number).drafts.empty(),
        "Reconnects must receive a fresh session number and workspace.");
    require(!reconnect.server.packet_snapshot(legacy.session_number, old_source.sequence),
        "A reconnect must not restore packet bytes under a retired session number.");

    reconnect.client_packet(framed(slot_packet(reconnect, byte{4}), COMPRESSION));
    modern.client_packet(new_frame);
    reconnect.expect_upstream(framed(slot_packet(reconnect, byte{4}), COMPRESSION));
    modern.expect_upstream(new_frame);

    require(reconnect.server.session_snapshots().size() == 2,
        "Replacing a legacy connection must preserve the modern connection's encrypted stream and protocol state.");

    reconnect.server.stop();
}

void test_shutdown_cancels_each_connection_once() {
    Fixture first;
    Fixture second(first.network, 772, SECOND_SECRET, byte{55});
    first.enter_play();
    second.enter_play();
    map<uint64_t, vector<uint64_t>> sends;
    map<uint64_t, vector<uint64_t>> cancelled;
    vector<uint64_t> closed;
    first.server.set_packet_observer([&](uint64_t number, const PlayPacketEvent& event) {
        if (event.delivery) {
            require(!event.delivery->written, "Shutdown before dispatch must report each pending write as cancelled.");

            cancelled[number].push_back(event.delivery->send_sequence);
        }
    });
    first.server.set_session_closed_observer([&](uint64_t number) { closed.push_back(number); });
    for (Fixture* connection : {&first, &second}) {
        for (unsigned slot = 0; slot < 3; ++slot) {
            const auto queued = first.server.script_send(connection->session_number, slot_packet(*connection, static_cast<byte>(slot)), C2S);

            require(queued.has_value(), "Each connection must accept independent pending injections.");

            sends[connection->session_number].push_back(*queued);
        }
    }
    first.server.stop();
    first.server.stop();

    require(cancelled == sends && closed == vector<uint64_t>{first.session_number, second.session_number},
        "Shutdown must cancel each connection's own sends and notify each closure once.");

    first.context.restart();
    first.context.run();

    require(cancelled == sends && closed.size() == 2 && first.server.session_snapshots().empty(),
        "Late I/O and timer callbacks must not duplicate outcomes or resurrect connections.");
}

}

int main() {
    test_encrypted_connections_and_workspaces_are_isolated();
    test_closure_leaves_other_replacements_active();
    test_mixed_protocols_and_reconnect();
    test_shutdown_cancels_each_connection_once();
}
