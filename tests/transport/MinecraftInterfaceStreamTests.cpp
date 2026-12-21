// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"
#include "codec/Hex.hpp"
#include "control/ProgramRunner.hpp"

namespace {

using namespace m1tmc;
using namespace test::proxy;
using test::require;
using nlohmann::json;

MinecraftPacket create_bar(Fixture& fixture, const SessionSnapshot& session, std::uint64_t owner, const ExecutionPermission& grant) {
    MinecraftPacket created{};
    fixture.server.set_packet_observer([&](auto, const PlayPacketEvent& event) {
        if (event.injected && !event.delivery) {
            created = {event.original.identifier, event.original.payload};
        }
    });
    const auto bar = fixture.server.update_interface(session, {owner, "boss_bar", {{"id", "course"}, {"text", "Checkpoint"}, {"progress", 0.5}}, grant});
    require(bar && bar->sequences.size() == 1, "Create a local boss bar.");
    require(created.identifier == test::play_packet_identifier(*session.protocol, S2C, "boss_bar") &&
        created.payload.size() > 17 && created.payload[16] == std::byte{0}, "Observe the locally generated boss UUID.");
    fixture.expect_client(framed(created, COMPRESSION));
    fixture.server.set_packet_observer({});

    auto remove = created;
    remove.payload.resize(17);
    remove.payload[16] = std::byte{1};
    return remove;
}

void inventory_clicks() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto clientbound = [&](const char* name, const vector<byte>& bytes) {
        return framed({test::play_packet_identifier(772, S2C, name), bytes}, COMPRESSION);
    };
    const auto serverbound = [&](const char* name, const char* hex) {
        return framed({test::play_packet_identifier(772, C2S, name), *decode_hex(hex, 64)}, COMPRESSION);
    };
    vector<byte> inventory{byte{0}, byte{17}, byte{46}};
    inventory.resize(39);
    const auto stone = *decode_hex("03010100050a0800047465787400044d696e6500", 32);
    inventory.insert(inventory.end(), stone.begin(), stone.end());
    inventory.resize(inventory.size() + 10);
    const auto initial = clientbound("window_items", inventory);
    fixture.server_packet(initial);
    fixture.expect_client(initial);
    vector<MinecraftPacket> sent;
    ProgramRunner runner(fixture.context, {}, {}, {}, {}, [&](auto) { return std::optional(session); }, {}, {}, {}, {},
        [&](const SessionSnapshot& target, const InterfaceRequest& command) { return fixture.server.update_interface(target, command); });
    fixture.server.set_packet_observer([&, observe = runner.observer()](auto number, const PlayPacketEvent& event) {
        if (event.injected && !event.delivery) {
            sent.push_back({event.original.identifier, event.original.payload});
        }
        observe(number, event);
    });
    const auto start = runner.run(session.number, 772, R"(protocol any
every 50ms limit 1
    minecraft open_menu {id: "guide", rows: 1, title: "Guide", items: [{slot: 4, item: "compass", action: "travel"}]}
end
on menu_click as click when click.menu == "guide" and click.action == "travel" and click.button == "left"
    minecraft update_menu {id: "guide", page: 2}
end
)");
    require(runner.snapshot().active(), start);
    fixture.until([&] { return sent.size() == 2 || !runner.snapshot().active(); });
    require(sent.size() == 2, runner.status());
    fixture.expect_client(joined(framed(sent[0], COMPRESSION), framed(sent[1], COMPRESSION)));
    const auto correction = clientbound("set_player_inventory", {byte{40}, byte{0}});
    const auto click = serverbound("window_click", "c0843d01000400000000");
    const auto shift = serverbound("window_click", "c0843d01000400010000");
    fixture.client_packet(joined(shift, click));
    const auto first = joined(framed(sent[1], COMPRESSION), correction);
    fixture.expect_client(joined(first, first));
    fixture.until([&] { return sent.size() == 3 || !runner.snapshot().active(); });
    require(sent.size() == 3, runner.status());
    const auto page = framed(sent[2], COMPRESSION);
    fixture.expect_client(page);
    fixture.client_packet(click);
    fixture.expect_client(joined(page, correction));
    require(runner.snapshot().handlers[1].invoked == 1, "Suppress stale and shift clicks.");

    const auto container = clientbound("open_window", *decode_hex("02000a080004746578740005436865737400", 24));
    fixture.server_packet(container);
    fixture.expect_client(joined(joined(clientbound("close_window", *decode_hex("c0843d", 3)), initial), container));
    const auto close = serverbound("close_window", "02");
    fixture.client_packet(joined(click, joined(serverbound("close_window", "c0843d"), close)));
    fixture.expect_upstream(close);

    const auto reused = clientbound("open_window", *decode_hex("c0843d000a080004746578740005436865737400", 24));
    const auto translated = clientbound("open_window", *decode_hex("bf843d000a080004746578740005436865737400", 24));
    fixture.server_packet(reused);
    fixture.expect_client(translated);
    const auto server_click = serverbound("window_click", "bf843d0a000300000000");
    fixture.client_packet(joined(click, joined(serverbound("close_window", "c0843d"), server_click)));
    fixture.expect_upstream(serverbound("window_click", "c0843d0a000300000000"));
    fixture.client_packet(serverbound("close_window", "bf843d"));
    fixture.expect_upstream(serverbound("close_window", "c0843d"));
    runner.stop();
    require(!fixture.peer.available() && !fixture.client.available(), "Only the real container traffic reaches the server.");
    fixture.server.set_packet_observer({});
}

void blocked_writes() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto grant = std::make_shared<std::atomic<bool>>(true);
    const InterfaceRequest title{1, "title", {{"text", "Hello"}}, grant, 2};
    const auto rejected = fixture.server.update_interface(session, title);
    require(!rejected && rejected.error().contains("64 packet"), "Reject the full display before the first frame if it exceeds the remaining budget.");
    require(fixture.server.update_interface(session, {1, {}, {}, {}})->sequences.empty(), "A rejected batch cannot own a title.");

    const auto id = test::play_packet_identifier(*session.protocol, S2C, "action_bar");
    const auto message = framed({id, *decode_hex("0a080004746578740002476f00", 13)}, COMPRESSION);
    const auto clear = framed({id, *decode_hex("0a08000474657874000000", 11)}, COMPRESSION);
    const InterfaceRequest overlay{1, "action_bar", {{"text", "Go"}}, grant};
    require(fixture.server.update_interface(session, overlay)->sequences.size() == 1, "Admit the local overlay.");
    fixture.expect_client(message);

    const auto hold_message = [&] {
        fixture.server.interception_command(session.number, {InterceptionAction::Arm, S2C, id});
        fixture.server_packet(message);
        fixture.until([&] { return fixture.server.interception_snapshot(session.number).held.has_value(); });
    };
    const auto drop_message = [&] {
        const auto held = fixture.server.interception_snapshot(session.number);
        InterceptionCommand drop{InterceptionAction::Drop};
        drop.sequence = held.held->sequence;
        drop.expected_revision = held.edit_revision;
        fixture.server.interception_command(session.number, drop);
    };

    hold_message();
    const auto deferred = fixture.server.update_interface(session, {1, {}, {}, {}});
    require(deferred && deferred->sequences.empty() && !deferred->notice.empty(), "Defer cancellation while clientbound packets are held.");
    drop_message();
    fixture.expect_client(clear);
    require(fixture.server.update_interface(session, overlay)->sequences.size() == 1, "A dropped server overlay cannot reserve the display.");
    fixture.expect_client(message);

    const auto remove = create_bar(fixture, session, 1, grant);
    hold_message();
    InterfaceRequest completed{1, {}, {}, {}};
    completed.let_messages_expire = true;
    const auto cleanup = fixture.server.update_interface(session, completed);
    require(cleanup && !cleanup->notice.empty(), "Defer bar removal when a short program completes during a hold.");
    drop_message();
    fixture.expect_client(framed(remove, COMPRESSION));
    const auto competing = fixture.server.update_interface(session, {2, "action_bar", {{"text", "Next"}}, grant});
    require(competing && !competing->notice.empty() && competing->sequences.empty(), "Deferred completion must leave the overlay to expire.");

    hold_message();
    fixture.server.interception_command(session.number, {InterceptionAction::Disable});
    fixture.expect_client(message);
    require(fixture.server.update_interface(session, {1, {}, {}, {}})->sequences.empty(), "A forwarded server overlay must survive local cleanup.");
    require(!fixture.peer.available() && !fixture.client.available(), "No extra client or server traffic after release.");
}

void clientbound_writes() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto permission = std::make_shared<std::atomic<bool>>(true);
    const InterfaceRequest request{123, "action_bar", {{"text", "Go"}}, permission};

    auto stale = session;
    ++stale.protocol_generation;
    require(!fixture.server.update_interface(stale, request), "Reject a changed protocol generation.");
    stale = session;
    stale.identity = "replacement";
    require(!fixture.server.update_interface(stale, request), "Reject a different session identity.");
    permission->store(false);
    require(!fixture.server.update_interface(session, request), "Reject revoked permission before encryption.");

    ProgramRunner runner(fixture.context, {}, {}, {}, {}, [&](auto) { return std::optional(session); }, {}, {}, {}, {},
        [&](const SessionSnapshot& target, const InterfaceRequest& command) { return fixture.server.update_interface(target, command); });
    fixture.server.set_packet_observer(runner.observer());
    const auto start = runner.run(session.number, *session.protocol, R"(protocol any
minecraft action_bar {text: "Go"}
minecraft action_bar {text: "Go"}
wait 10000
)");
    require(runner.snapshot().active(), start);

    const auto id = test::play_packet_identifier(*session.protocol, S2C, "action_bar");
    const auto message = framed({id, *decode_hex("0a080004746578740002476f00", 13)}, COMPRESSION);
    fixture.expect_client(message);
    fixture.until([&] { return runner.snapshot().written == 1; });
    require(runner.snapshot().queued == 1 && !runner.snapshot().unconfirmed, "One batch admission must yield one confirmed write.");
    runner.stop();

    const auto clear = framed({id, *decode_hex("0a08000474657874000000", 11)}, COMPRESSION);
    fixture.expect_client(clear);
    fixture.until([&] { return runner.snapshot().written == 2; });
    require(fixture.peer.available() == 0 && fixture.client.available() == 0, "Cancellation must only clear the selected client once.");

    const auto short_run = runner.run(session.number, *session.protocol, "protocol any\nminecraft action_bar {text: \"Go\"}");
    require(runner.snapshot().active(), short_run);
    fixture.expect_client(message);
    fixture.until([&] { return runner.phase() == ProgramPhase::Completed && runner.snapshot().written == 1; });
    require(runner.snapshot().queued == 1 && !fixture.client.available(), "Normal completion must leave the overlay to expire in Minecraft.");
    fixture.server_packet(message);
    fixture.expect_client(message);
    require(!fixture.peer.available(), "A short-lived overlay only reaches the client.");
    fixture.server.set_packet_observer({});
}

void atmosphere_updates() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto grant = std::make_shared<std::atomic<bool>>(true);
    const auto id = test::play_packet_identifier(*session.protocol, S2C, "update_time");
    const auto clock = [&](const char* hex) { return framed({id, *decode_hex(hex, 17)}, COMPRESSION); };
    const auto initial = clock("0000000000000001000000000000000201");
    fixture.server_packet(initial);
    fixture.expect_client(initial);
    require(fixture.server.update_interface(session, {5, "set_time", {{"ticks", 100}}, grant})->sequences.size() == 1, "Admit the owned clock.");
    fixture.expect_client(clock("0000000000000001000000000000006400"));
    const auto next = clock("0000000000000003000000000000000401");
    fixture.server_packet(next);
    fixture.expect_client(clock("0000000000000003000000000000006400"));
    require(fixture.server.update_interface(session, {5, {}, {}, {}})->sequences.size() == 1, "Cancel and restore.");
    fixture.expect_client(next);

    require(fixture.server.update_interface(session, {6, "set_time", {{"ticks", 200}}, grant})->sequences.size() == 1, "Allow a new clock owner.");
    fixture.expect_client(clock("000000000000000300000000000000c800"));
    fixture.server.interception_command(session.number, {InterceptionAction::Arm, S2C, id});
    const auto held = clock("0000000000000005000000000000000601");
    fixture.server_packet(held);
    fixture.until([&] { return fixture.server.interception_snapshot(session.number).held.has_value(); });
    const auto pending = fixture.server.update_interface(session, {6, {}, {}, {}});
    require(pending && pending->sequences.empty() && !pending->notice.empty(), "Defer restoration until the held clock is resolved.");
    fixture.server.interception_command(session.number, {InterceptionAction::Disable});
    fixture.expect_client(joined(clock("000000000000000500000000000000c800"), held));
    require(!fixture.peer.available() && !fixture.client.available(), "Replace each server clock exactly once on the selected client.");
}

void local_displays() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto grant = std::make_shared<std::atomic<bool>>(true);
    std::vector<MinecraftPacket> sent;
    ProgramRunner runner(fixture.context, {}, {}, {}, {}, [&](auto) { return std::optional(session); }, {}, {}, {}, {},
        [&](const SessionSnapshot& target, const InterfaceRequest& command) { return fixture.server.update_interface(target, command); });
    fixture.server.set_packet_observer([&, observe = runner.observer()](auto number, const PlayPacketEvent& event) {
        if (event.injected && !event.delivery) {
            sent.push_back({event.original.identifier, event.original.payload});
        }
        observe(number, event);
    });
    const auto options = world_visual_defaults("virtual_entity");
    require(!fixture.server.update_interface(session, {8, "virtual_entity", options, grant, 1}), "Reject partial spawn before encryption.");
    const auto started = runner.run(session.number, *session.protocol, R"(protocol any
let samples = record_movement([[0, 0, 64, 0]], 1000, [4, 66, 0])
minecraft virtual_entity {id: "probe", position: movement_at(samples, 500)}
wait 10000
)");
    require(runner.snapshot().active(), started);
    fixture.until([&] { return sent.size() == 2 && runner.snapshot().written == 2; });
    require(runner.snapshot().queued == 2 && !runner.snapshot().unconfirmed, "Admit and write a display and its style.");
    fixture.expect_client(joined(framed(sent[0], COMPRESSION), framed(sent[1], COMPRESSION)));

    const auto interact = test::play_packet_identifier(*session.protocol, C2S, "use_entity");
    const auto local = framed({interact, *decode_hex("feffffff0f0100", 7)}, COMPRESSION);
    const auto real = framed({interact, *decode_hex("050100", 3)}, COMPRESSION);
    fixture.client_packet(joined(local, real));
    fixture.expect_upstream(real);
    runner.stop();
    fixture.until([&] { return runner.snapshot().written == 3; });
    require(sent.size() == 3, "Remove only the owned entity.");
    const auto destroy = test::play_packet_identifier(*session.protocol, S2C, "entity_destroy");
    fixture.expect_client(framed({destroy, *decode_hex("01feffffff0f", 6)}, COMPRESSION));
    fixture.client_packet(joined(local, real));
    fixture.expect_upstream(real);
    require(!fixture.peer.available() && !fixture.client.available(), "Delayed interaction cannot escape after cleanup.");
    fixture.server.set_packet_observer({});
}

void server_takeover() {
    Fixture fixture;
    fixture.enter_play();
    const auto session = fixture.server.session_snapshots().front();
    const auto id = test::play_packet_identifier(*session.protocol, S2C, "action_bar");
    const auto message = framed({id, *decode_hex("0a080004746578740002476f00", 13)}, COMPRESSION);
    const auto grant = std::make_shared<std::atomic<bool>>(true);
    const auto shown = fixture.server.update_interface(session, {5, "action_bar", {{"text", "Go"}}, grant});
    require(shown && shown->sequences.size() == 1, "The cleared area must become available.");
    fixture.expect_client(message);
    fixture.server_packet(message);
    fixture.expect_client(message);
    const auto cleanup = fixture.server.update_interface(session, {5, {}, {}, {}});
    require(cleanup && cleanup->sequences.empty(), "The server's overlay must survive the old owner.");

    const auto remove = create_bar(fixture, session, 9, grant);
    const auto transition = framed({test::play_packet_identifier(*session.protocol, S2C, "start_configuration"), {}}, COMPRESSION);
    fixture.server_packet(transition);
    fixture.expect_client(joined(framed(remove, COMPRESSION), transition));
    fixture.until([&] { return fixture.server.session_snapshots().front().protocol_generation != session.protocol_generation; });
    require(!fixture.server.update_interface(session, {9, "remove_boss_bar", {{"id", "course"}}, grant}), "The old Play binding must not send into Configuration.");
    require(fixture.peer.available() == 0, "Interface effects must never reach the upstream peer.");
}

}

int main() {
    return m1tmc::test::run([] {
        inventory_clicks();
        local_displays();
        clientbound_writes();
        blocked_writes();
        atmosphere_updates();
        server_takeover();
        return 0;
    });
}
