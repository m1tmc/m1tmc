// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/TuiWorkspaceTestSupport.hpp"
#include "ui/TerminalTestSupport.hpp"
#include "ui/terminal/TerminalUi.hpp"

#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <csignal>
#include <iostream>

namespace m1tmc::test::tui {

using m1tmc::PacketDirection;
using m1tmc::PacketHistory;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::TerminalUi;
using std::byte;
using std::string;
using std::string_view;
using std::vector;

struct InterceptFixture {
    m1tmc::PacketInterception queue;

    m1tmc::InterceptionWorkspaceAccess access() {
        m1tmc::InterceptionWorkspaceAccess result;
        result.snapshot = [this](auto) { return snapshot(); };
        result.command = [this](auto number, const auto& request) { return command(number, request); };

        return result;
    }

    m1tmc::InterceptionSnapshot snapshot() {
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
    }

    string command(std::uint64_t number, const m1tmc::InterceptionCommand& command) {
        if (command.action == m1tmc::InterceptionAction::Arm) {
            require(queue.arm(command.direction, command.identifier, std::chrono::milliseconds(command.timeout_ms)).has_value(), "Terminal fixture must arm.");

            queue.offer({command.identifier, {byte{0}, byte{7}}}, {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, command.direction}, 77, {byte{1}}, m1tmc::PacketInterception::Clock::now());

            return string("Fixture held sequence 77.");
        }

        require(command.sequence == 77, "Terminal action must use the fixture held sequence.");

        if (
            command.action == m1tmc::InterceptionAction::Edit ||
            command.action == m1tmc::InterceptionAction::EditField ||
            command.action == m1tmc::InterceptionAction::Reset
        ) {
            std::expected<void, string> result;

            if (command.action == m1tmc::InterceptionAction::Edit) {
                result = queue.edit(77, command.payload);
            } else if (command.action == m1tmc::InterceptionAction::EditField) {
                result = queue.edit_field(77, command.expression);
            } else {
                result = queue.reset(77);
            }

            return result ? string("Fixture edit saved locally.") : result.error();
        }

        string action;

        if (command.action == m1tmc::InterceptionAction::Drop) {
            action = "drop";
        } else if (queue.edited()) {
            action = "forward edited";
        } else {
            action = "forward";
        }

        const auto output = command.action == m1tmc::InterceptionAction::Forward ? queue.forward(77, std::nullopt) : queue.release(77, command.action == m1tmc::InterceptionAction::Drop);

        require(output.has_value(), "Terminal fixture release must succeed.");

        return "Fixture " + action + " session " + std::to_string(number) + " sequence 77.";
    }
};

void run_terminal_fixture(bool disconnect, bool packet_json, bool packet_testing, bool byte_preview) {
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
        auto digging = packet(4, PacketDirection::ClientToServer, m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES, "block_dig"));
        digging.original.payload = {byte{0}, byte{0}, byte{0}, byte{0xe4}, byte{0xc0}, byte{0}, byte{0x1a}, byte{0x30}, byte{0x72}, byte{1}, byte{1}};
        history.record(digging);
    }
    vector<SessionSnapshot> sessions{
        {1, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true},
        {2, ProtocolState::Play, MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, true, true}
    };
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
        m1tmc::PacketVariationWorkspace workspace;
        m1tmc::ScriptWorkspaceAccess scripts;

        if (packet_testing) {
            scripts.directory = m1tmc::default_script_directory();
        }

        TerminalUi ui(
            context, [&sessions] { return sessions; }, [&history](auto, const auto& filter) { return history.snapshot(filter); }, drafts.access(), {},
            interception.access(), scripts);

        if (packet_testing) {
            ui.set_packet_testing({[&](auto, auto draft, const auto& specification) { return workspace.generate(drafts.store, draft, specification); },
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

        if (packet_testing) {
            require(drafts.sent == 0, "Mutation preview fixture must not send packets.");
        }
    }

    terminal.verify();

    std::cout << "Draft sends: " << total_sends << '\n';
    std::cout << (packet_testing ? "Mutation terminal restored. No sends.\n" : "Terminal restored.\n");
}

}
