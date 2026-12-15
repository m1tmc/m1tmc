// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"

namespace m1tmc::test::programs {

void test_packet_capture_parser() {
    for (const auto& source : {
        "capture-packet p\nsend p",
        "await c2s 52 100\ncapture-packet\nsend c2s 12 -",
        "await c2s 52 100\ncapture-packet c2s\nsend c2s 12 -",
        "await c2s 52 100\ncapture-packet p extra\nsend p",
        "await c2s 52 100\nif 1 == 1\ncapture-packet p\nend\nsend p",
        "if 1 == 1\nawait c2s 52 100\nend\ncapture-packet p\nsend p"
    }) {
        require(!parse_program(source), "Capture requires a definite match and an unconditionally declared template.");
    }

    require(parse_program("await c2s 52 100\ncapture-packet p\nset p slotId=0\nsend p").has_value(), "Captured layouts must be validated at runtime.");
    require(!parse_program("await c2s 52 100\ncapture-packet p\nset p broken\nsend p"), "Dynamic edits must still validate their syntax.");

    string source = "await c2s 52 100\n";

    for (int i = 0; i < 33; ++i) {
        source += "capture-packet p" + std::to_string(i) + "\n";
    }

    require(!parse_program(source + "send p0"), "Captured templates must share the template count limit.");
}

void test_packet_capture_snapshot() {
    boost::asio::io_context context;
    unsigned sends = 0;
    string trace;
    auto event = slot_event();
    event.original.identifier = 17;
    event.original.payload = {
        std::byte{1},
        std::byte{1},
        std::byte{0},
        std::byte{16},
        std::byte{0},
        std::byte{0},
        std::byte{1},
        std::byte{0},
        std::byte{16},
        std::byte{0},
        std::byte{1},
        std::byte{0x90},
        std::byte{7},
        std::byte{2},
        std::byte{0},
        std::byte{0}
    };
    const auto payload = event.original.payload;
    ProgramRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            require(
                session == 7 &&
                packet.identifier == 17 &&
                packet.payload == payload &&
                direction == PacketDirection::ClientToServer,
                "Fresh capture must preserve the entire original packet and session."
            );

            return ++sends;
        },
        [&](string line) {
            trace += line + "\n";
        }, {}, {}, m1tmc::test::programs::play_session);

    require(runner.run(7, 772, "await c2s 0x11 1000\ncapture-packet click\nsend click").contains("started"), "Fresh click capture must start.");

    require(context.run_one_for(std::chrono::seconds(1)) == 1, "Capture fixture dispatch must complete before the deadline.");
    require(runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket, "Capture must enter Await before its original packet is observed.");

    runner.observer()(7, event);
    event.original.payload.clear();

    require(sends == 0, "Capturing must never send inline.");

    context.run();

    require(sends == 1 && trace.contains("captured original packet 123, 16 payload bytes. Nothing sent."), "Capture trace must identify its independent snapshot.");
}

void test_capture_wide_integer() {
    boost::asio::io_context context;
    auto event = slot_event();
    event.original.identifier = 0x1b;
    event.original.payload.clear();
    append_big_endian(event.original.payload, 9007199254740993ULL, 8);
    unsigned sends = 0;
    ProgramRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            auto expected = event.original.payload;
            expected.back() = std::byte{2};
            require(session == 7 && direction == PacketDirection::ClientToServer && packet.identifier == 0x1b && packet.payload == expected, "The edited Keep Alive must preserve the exact increment.");
            return ++sends;
        },
        {}, {}, {}, play_session);

    const auto source = R"(protocol 772
await c2s 0x1b 1000
capture value keepAliveId
capture-packet ping
if value > 9007199254740992
    value = value + 1
    show to_string(value)
    set-value ping keepAliveId value
    send ping
end)";
    const auto started = runner.run(7, 772, source);
    require(started.contains("started"), started);
    run_until(context, [&] { return runner.snapshot().phase == ProgramPhase::AwaitingPacket; }, "Wait for Keep Alive.");
    runner.observer()(7, event);
    context.run();

    const auto result = runner.snapshot();
    require(result.phase == ProgramPhase::Completed && sends == 1, "The adjacent integer comparison must take the send branch.");
    require(result.shown_values->at(7)->value == "9007199254740994", "Native conversion must see the exact assignment.");
}

void test_packet_capture_multiple_matches() {
    boost::asio::io_context context;
    unsigned sends = 0;
    ProgramRunner runner(
        context,
        [&](uint64_t, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            if (sends == 0) {
                require(
                    packet.identifier == 52 &&
                    packet.payload == std::vector<std::byte>{std::byte{0}, std::byte{5}} &&
                    direction == PacketDirection::ClientToServer,
                    "A later await must not overwrite an earlier template."
                );

            } else {
                require(
                    packet.identifier == 32767 &&
                    packet.payload.empty() &&
                    direction == PacketDirection::ServerToClient,
                    "A second capture must use its own match context."
                );
            }

            return ++sends;
        },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);

    require(runner.run(7, 772, "await c2s 52 1000\n" "capture-packet first\n" "await s2c 32767 1000\n" "capture-packet second\n" "send first\n" "send second") .contains("started"), "Multiple captures must start.");

    m1tmc::test::run_until(context, [&] {
        const auto state = runner.snapshot();

        return state.phase == m1tmc::ProgramPhase::AwaitingPacket && state.active_source_line == 1;
    },
        "The first capture must enter its own Await before observation delivery.");
    runner.observer()(7, slot_event());
    m1tmc::test::run_until(context, [&] {
        const auto state = runner.snapshot();

        return state.phase == m1tmc::ProgramPhase::AwaitingPacket && state.active_source_line == 3;
    },
        "The second capture must enter its own Await before observation delivery.");

    require(sends == 0 && runner.status().contains("waiting at line 3"), "First capture must not send before the second match.");

    auto event = slot_event();
    ++event.sequence;
    event.original.identifier = 32767;
    event.original.context.direction = PacketDirection::ServerToClient;
    event.original.payload.clear();
    runner.observer()(7, event);
    context.run();

    require(sends == 2, "Independent templates must both replay.");
}

void test_packet_capture_edit_and_limits() {
    const auto run = [](string_view scenario, const string& source, std::size_t size, bool success, string_view failure, bool edited) {
        boost::asio::io_context context;
        unsigned sends = 0;
        auto event = slot_event();

        if (size != 2) {
            ++event.sequence;
            event.original.identifier = 32767;
            event.original.payload.assign(size, std::byte{0x42});
            event.original.context.direction = PacketDirection::ServerToClient;
        }

        ProgramRunner runner(
            context,
            [&](uint64_t, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
                require(packet.identifier == event.original.identifier && direction == event.original.context.direction, "Capture must replace template ID and direction.");

                auto expected = event.original.payload;

                if (edited) {
                    expected[1] = std::byte{0};
                }

                require(packet.payload == expected, "Edits must affect only the captured template.");

                return ++sends;
            },
            [](string) {
            }, {}, {}, m1tmc::test::programs::play_session);

        require(runner.run(7, 772, source).contains("started"), "Capture test must parse.");

        m1tmc::test::run_until(context, [&] {
            return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
        },
            string(scenario) + ": capture must enter Await before observation delivery.");

        require(sends == 0, string(scenario) + ": no packet may be sent before the capture observation.");

        runner.observer()(7, event);

        require(sends == 0, string(scenario) + ": observing a capture must not send inline.");

        context.run();

        const auto expected_phase = success ? m1tmc::ProgramPhase::Completed : m1tmc::ProgramPhase::Failed;

        require(
            sends == (success ? 1U : 0U) &&
            runner.snapshot().phase == expected_phase &&
            runner.status().contains(success ? "completed" : failure),
            string(scenario) + ": capture must enforce runtime limits before sending; sends=" + std::to_string(sends) + "; " + runner.status()
        );

        if (edited) {
            require(event.original.payload[1] == std::byte{5}, "Template edits must preserve the source event.");
        }
    };
    run("editable capture", "await c2s 52 1000\ncapture-packet p\nset p slotId=0\nsend p", 2, true, "", true);
    run("invalid typed edit", "await c2s 52 1000\ncapture-packet p\nset p slotId=9\nsend p", 2, false, "failed at line 3", false);
    run("empty capture replacing a template", "packet p c2s 52 0000\nawait s2c 32767 1000\ncapture-packet p\nsend p", 0, true, "", false);
    run("oversized capture", "await s2c 32767 1000\ncapture-packet p\nsend p", 4097, false, "4 KiB", false);
    string source = "await s2c 32767 1000\n";

    for (int i = 0; i < 16; ++i) {
        source += "capture-packet p" + std::to_string(i) + "\n";
    }

    run("replacement at the template budget", source + "capture-packet p0\nsend p0", 4096, true, "", false);
    run("template budget overflow", source + "capture-packet overflow\nsend p0", 4096, false, "budget", false);
}

}
