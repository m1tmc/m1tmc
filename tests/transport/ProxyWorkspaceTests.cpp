// SPDX-License-Identifier: MPL-2.0

#include "ProxyStreamTests.hpp"
#include "ProxyTestSupport.hpp"
#include "control/PacketCampaign.hpp"
#include "control/PacketCampaignWorkspace.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using m1tmc::test::require;

namespace m1tmc::test::stream {

using boost::asio::buffer;
using boost::asio::write;
using m1tmc::DraftAction;
using m1tmc::encode_varint;
using m1tmc::InterceptionAction;
using m1tmc::MinecraftPacket;
using m1tmc::PacketCampaignOptions;
using m1tmc::PacketCampaignRunner;
using m1tmc::PacketCampaignStatus;
using m1tmc::PacketCampaignWindowStatus;
using m1tmc::PacketDirection;
using m1tmc::parse_packet_campaign_evidence;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::serialize_packet_campaign_evidence;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::encrypted;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using m1tmc::test::proxy::S2C;
using m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using m1tmc::test::v772::find_play_packet_identifier;
using std::byte;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;

void test_encrypted_campaign() {
    Fixture fixture;
    fixture.enter_play();

    const auto history = fixture.server.history_snapshot(fixture.session_number, {});
    const auto slot_identifier = m1tmc::test::play_packet_identifier(fixture.protocol_version, C2S, "held_item_slot");
    const auto selected = std::ranges::find_if(history.entries, [&](const auto& entry) {
        return entry.packet.identifier == slot_identifier &&
            entry.context.direction == C2S &&
            entry.context.state == ProtocolState::Play &&
            entry.context.protocol_version == fixture.protocol_version &&
            !entry.injected;
    });

    require(selected != history.entries.end(), "The campaign fixture must retain the original C2S Play held-item-slot packet.");
    require(selected->packet.payload == vector<byte>{byte{0}, byte{5}}, "The campaign source must retain the fixture's selected slot.");

    const auto source = *selected;
    const auto draft = fixture.server.create_draft(fixture.session_number, source);

    require(draft.has_value(), draft ? "" : "Campaign source must become a draft: " + draft.error());

    const auto recipe = parse_packet_mutation_recipe("field slotId 0,9,1");
    const auto generated = fixture.server.generate_mutations(1, *draft, *recipe);

    require(generated.has_value(), "The active session must generate campaign cases.");
    require(!fixture.server.mutation_snapshot(1, "stale"), "Stale batch identities must not select the current batch.");

    const auto batch = fixture.server.mutation_snapshot(1, generated->id);

    require(batch.has_value(), "Campaign execution must use the session's authoritative batch.");

    vector<PlayPacketEvent> events;

    PacketCampaignRunner runner(
        fixture.context,
        [&](uint64_t number, const MinecraftPacket& packet, PacketDirection direction, uint64_t replay_of) {
            return fixture.server.script_send(number, packet, direction, replay_of);
        },
        [&](uint64_t number) -> optional<m1tmc::SessionSnapshot> {
            for (const auto& session : fixture.server.session_snapshots()) {
                if (session.number == number) {
                    return session;
                }
            }

            return {};
        });
    fixture.server.set_packet_observer([observer = runner.observer(), &events](uint64_t number, const PlayPacketEvent& event) {
        events.push_back(event);
        observer(number, event);
    });
    fixture.server.set_session_closed_observer(runner.closed_observer());
    const auto zero = framed({0x34, {byte{0}, byte{0}}}, COMPRESSION);
    const auto one = framed({0x34, {byte{0}, byte{1}}}, COMPRESSION);
    PacketCampaignOptions options{1, 3, 5};
    options.response_ms = 100;

    require(runner.start(1, *batch, options).has_value(), "The encrypted campaign must start.");

    fixture.expect_upstream(zero);
    fixture.until([&] { return runner.snapshot().cases[0].responses.status == PacketCampaignWindowStatus::Open; });
    const MinecraftPacket inventory{find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "set_slot"), {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}}};
    const auto inventory_frame = framed(inventory, COMPRESSION);

    fixture.server_packet(inventory_frame);

    fixture.expect_client(inventory_frame);
    fixture.expect_upstream(one);

    fixture.until([&] { return runner.snapshot().cases[2].responses.status == PacketCampaignWindowStatus::Open; });
    vector<byte> position_payload = encode_varint(1);

    for (int component = 0; component < 6; ++component) {
        m1tmc::test::append_big_endian(position_payload, 0, 8);
    }

    for (int component = 0; component < 3; ++component) {
        m1tmc::test::append_big_endian(position_payload, 0, 4);
    }

    const MinecraftPacket position{find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "position"), move(position_payload)};
    const auto position_frame = framed(position, COMPRESSION);

    fixture.server_packet(position_frame);

    fixture.expect_client(position_frame);

    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Completed; });
    const auto result = runner.snapshot();

    require(result.cases[0].responses.inventory_updates == 1 && result.cases[2].responses.player_corrections == 1, "Encrypted replies must remain associated with separate confirmed-write observation windows.");
    require(
        result.cases[0].responses.packets[0].packet.payload == inventory.payload &&
        result.cases[2].responses.packets[0].packet.payload == position.payload,
        "Response analysis must preserve original decoded wire bytes without changing forwarding."
    );

    const auto evidence = serialize_packet_campaign_evidence(result);

    require(evidence.has_value(), "Actual encrypted campaign evidence must be serializable.");

    const auto reopened = parse_packet_campaign_evidence(*evidence);

    require(reopened && serialize_packet_campaign_evidence(*reopened) == evidence, "Actual encrypted campaign evidence, including a skipped case, must reopen with exact candidate and response bytes.");

    size_t injections = 0;

    size_t deliveries = 0;

    for (const auto& event : events) {
        if (event.injected) {
            ++injections;

            require(event.replay_of == source.sequence && !event.draft_id, "Campaign captures must retain local source provenance without creating drafts.");
        }

        if (event.delivery) {
            ++deliveries;

            require(event.delivery->written, "Completed campaign cases must have real socket write receipts.");
        }
    }

    require(injections == 2 && deliveries == 2, "Rejected cases must not appear on the encrypted wire or as successful sends.");
    require(runner.start(1, *batch, {1, 3, 5000}).has_value(), "The same batch must support a subsequent explicit run.");

    fixture.expect_upstream(zero);

    runner.stop();
    fixture.context.restart();
    fixture.context.run_for(milliseconds(10));

    require(runner.snapshot().status == PacketCampaignStatus::Stopped && fixture.peer.available() == 0, "Cancellation during pacing must leave no extra encrypted traffic.");

    const auto original = framed({0x34, {byte{0}, byte{5}}}, COMPRESSION);
    const auto forwarded = original;

    fixture.client_packet(original);

    fixture.expect_upstream(forwarded);

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });

    require(runner.start(1, *batch, {1, 1, 0}).has_value(), "A campaign must use the ordinary injection validation path.");

    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Failed; });

    require(fixture.peer.available() == 0, "A held packet must block campaign injection without adding encrypted bytes.");

    const auto held = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held});

    fixture.expect_upstream(forwarded);

    require(runner.start(1, *batch, {1, 3, 5000}).has_value(), "The campaign must remain usable after cancellation and normal forwarding.");

    fixture.expect_upstream(zero);

    fixture.peer.close();
    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Failed; });

    require(fixture.server.session_snapshots().empty(), "A disconnected campaign must not retain or migrate its original session.");

    fixture.server.set_packet_observer({});
    fixture.server.set_session_closed_observer({});
}

void test_encrypted_stream_and_interception() {
    Fixture fixture;
    fixture.enter_play();

    const MinecraftPacket unknown{0x7fff, vector<byte>(100000, byte{91})};
    const auto original_difficulty = framed({0x0a, {byte{1}, byte{1}}}, COMPRESSION);
    const auto forwarded_difficulty = original_difficulty;

    fixture.server_packet(joined(original_difficulty, framed(unknown, COMPRESSION)));

    fixture.expect_client(joined(forwarded_difficulty, framed(unknown, COMPRESSION)));

    const auto opaque = framed(unknown, COMPRESSION);
    const auto client_data = encrypted(fixture.client_encryptor, opaque);
    write(fixture.client, buffer(client_data.data(), 1));
    fixture.context.restart();
    fixture.context.run_for(milliseconds(5));
    write(fixture.client, buffer(client_data.data() + 1, client_data.size() - 1));

    fixture.expect_upstream(opaque);

    const auto history = fixture.server.history_snapshot(1, {});
    const auto slot = std::find_if(history.entries.begin(), history.entries.end(), [](const auto& entry) { return entry.packet.identifier == 0x34 && entry.context.direction == C2S; });
    const auto difficulty = std::find_if(history.entries.begin(), history.entries.end(), [](const auto& entry) { return entry.packet.identifier == 0x0a && entry.context.direction == S2C; });

    require(slot != history.entries.end() && slot->packet.payload == vector<byte>{byte{0}, byte{5}}, "History must retain original client bytes before interception.");
    require(difficulty != history.entries.end() && difficulty->packet.payload == vector<byte>{byte{1}, byte{1}}, "History must retain original server bytes before interception.");

    const auto created = fixture.server.create_draft(1, *slot);

    require(created.has_value(), "An original captured packet must create an independent draft.");

    const auto rejected = fixture.server.change_draft(1, {DraftAction::Edit, *created, {byte{0}, byte{9}}, {}});

    require(!rejected, "Invalid draft edits must return an error without sending.");

    const auto edited = fixture.server.change_draft(1, {DraftAction::EditField, *created, {}, "slotId=8"});

    require(edited.has_value(), "Schema field edits must save locally.");
    require(fixture.server.draft_snapshot(1).sends.empty(), "Creating and editing a draft must not queue a send.");

    const auto sent = fixture.server.send_draft(1, *created);

    require(sent.has_value(), "The explicit send operation must return its queued sequence.");

    fixture.expect_upstream(framed({0x34, {byte{0}, byte{8}}}, COMPRESSION));

    const auto drafts = fixture.server.draft_snapshot(1);

    require(drafts.drafts.front().original_payload == vector<byte>{byte{0}, byte{5}}, "Draft edits and sends must preserve the captured original.");
    require(
        drafts.sends.size() == 1 &&
        drafts.sends.front().sequence == *sent &&
        drafts.sends.front().written == true,
        "A socket write must update only its matching draft send."
    );

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34, 0, 30000});

    const auto follower = framed({0x7fff, {byte{92}}}, COMPRESSION);

    fixture.client_packet(joined(framed({0x34, {byte{0}, byte{7}}}, COMPRESSION), follower));
    fixture.until([&] { return fixture.server.interception_snapshot(1).frames == 2; });
    const auto held = fixture.server.interception_snapshot(1);

    require(held.held && held.held->packet.payload == vector<byte>{byte{0}, byte{7}}, "Interception must select the original outgoing packet and retain its followers.");
    require(!fixture.server.script_send(1, {0x34, {byte{0}, byte{8}}}, C2S), "Injection must stay blocked in a held direction.");
    require(!fixture.server.send_draft(1, *created), "Draft sends must also stay blocked in a held direction.");

    const auto injection = fixture.server.script_send(1, {0x0a, {byte{2}, byte{0}}}, S2C);

    require(injection.has_value(), "The opposite direction must remain injectable during a hold.");

    fixture.expect_client(framed({0x0a, {byte{2}, byte{0}}}, COMPRESSION));

    fixture.server.interception_command(1, {InterceptionAction::Edit, C2S, 0, held.held->sequence, 5000, {byte{0}, byte{6}}});
    fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held.held->sequence});

    fixture.expect_upstream(joined(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION), follower));

    fixture.until([&] {
        const auto snapshot = fixture.server.interception_snapshot(1);

        return snapshot.last_write && snapshot.last_write->written;
    });

    require(!fixture.server.interception_snapshot(1).held, "Writing an edited hold must release the head and its unchanged followers.");

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(framed({0x34, {byte{0}, byte{3}}}, COMPRESSION));
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto dropped = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.interception_command(1, {InterceptionAction::Drop, C2S, 0, dropped});
    fixture.client_packet(follower);

    fixture.expect_upstream(follower);

    require(fixture.server.session_snapshots().size() == 1, "Dropping a held frame must leave the encrypted stream usable.");
}

}
