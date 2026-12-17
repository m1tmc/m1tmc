// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"

namespace m1tmc::test::programs {

void test_output_and_defaults() {
    boost::asio::io_context context;
    ProgramRunner runner(context, {}, {});
    const string source = R"(input exact number = 9007199254740993
input enabled boolean = true
input settings object = {"limit":2}
for each item in range(34) limit 34
    show item
    show choose(enabled, exact, settings.limit)
end
)";
    const auto parsed = parse_program(source);
    require(parsed && validate_program_inputs(*parsed, {}) && !validate_program_inputs(*parsed, {{"extra", false}}), "Only declared values can override portable defaults.");
    require(!parse_program("input n number = true\nshow n") &&
        !parse_program("input n number = abs(-1)\nshow n") &&
        !parse_program_default("list", R"([{"kind":"entity_reference"}])") &&
        !parse_program(R"(input target object = {"kind":"entity_reference"}
show target)"), "Defaults must be typed portable data.");

    require(runner.run(0, parsed->protocol_version, source).contains("started locally"), "Run locally with defaults.");
    context.run();
    const auto state = runner.snapshot();
    require(state.phase == ProgramPhase::Completed && state.output && state.output->entries.size() == 64 &&
        state.output->omitted == 4 && state.shown_values->size() == 2, "Retain the last 64 visits separately from per-line values.");
    for (size_t i = 0; i < 64; i += 2) {
        const auto& entries = state.output->entries;
        require(entries[i]->line == 5 && entries[i]->value == i / 2 + 2 && entries[i + 1]->line == 6 &&
            entries[i + 1]->value.dump() == "9007199254740993", "Repeated Show results preserve evaluation order and exact integers.");
    }

    context.restart();
    runner.run(0, parsed->protocol_version, source, nullptr, {}, {{"enabled", false}});
    context.run();
    require(runner.snapshot().output->entries.back()->value == 2 &&
        state.output->entries.back()->value.dump() == "9007199254740993", "One override must preserve other defaults and prior evidence.");
}

void test_local_execution() {
    test_output_and_defaults();
    boost::asio::io_context context;
    unsigned network_accesses = 0;
    ProgramRunner runner(
        context,
        [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            ++network_accesses;

            return 1;
        },
        {}, {}, {},
        [&](auto) -> std::optional<m1tmc::SessionSnapshot> {
            ++network_accesses;

            return {};
        });

    for (const auto protocol : {47, 769, m1tmc::default_protocol_version()}) {
        auto source = "protocol " + std::to_string(protocol) + "\nshow 20 + 22\n";

        require(!m1tmc::program_requires_session(*parse_program(source)) && runner.run(0, protocol, source).contains("started locally"), "Native calculations must be accepted without a connection or session reader for supported protocols.");

        source.clear();
        context.restart();
        context.run();
        const auto result = runner.snapshot();

        require(
            result.phase == m1tmc::ProgramPhase::Completed &&
            result.session == 0 &&
            result.shown_values->begin()->second->value == 42 &&
            network_accesses == 0,
            "Local execution must compute its immutable source without accessing network callbacks or fabricating a session."
        );
    }

    for (const auto& source : {
        "protocol 772\nsend c2s 0x7fff -\n",
        "protocol 772\non packet serverbound as packet\nshow 1\nend\n",
        "protocol 772\nawait c2s 0x7fff 10\nsend c2s 0x7fff -\n",
        "protocol 772\nif 1 == 0\nsend c2s 0x7fff -\nend\n"
    }) {
        const auto parsed = parse_program(source);
        const auto run = runner.snapshot().run_id;

        require(
            parsed &&
            m1tmc::program_requires_session(*parsed) &&
            runner.run(0, 772, source).contains("compatible Minecraft connection") &&
            runner.snapshot().run_id == run,
            "Every network operation, including an unvisited branch, must be rejected before local execution starts."
        );
    }

    const string cancellable = "protocol 772\nwait 1\nshow 42\n";
    m1tmc::ExecutionPermission permission = std::make_shared<std::atomic<bool>>(false);

    require(runner.run(0, 772, cancellable, nullptr, permission).contains("cancelled before acceptance"), "Revoking execution permission before a queued request is accepted must prevent even a local script from starting.");

    permission = std::make_shared<std::atomic<bool>>(true);

    require(runner.run(0, 772, cancellable, nullptr, permission).contains("started locally"), "Ordinary scripts must use the same explicit execution permission as forwarding workflows.");

    context.restart();
    context.poll_one();
    permission->store(false);
    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Stopped && network_accesses == 0, "Revocation between engine turns must stop later script steps without accessing a Minecraft session.");

    const string delayed = "protocol 772\nlet counter = 42\nwait 1000\nshow counter\n";

    require(runner.run(0, 772, delayed).contains("started locally"), "A local delayed calculation must remain cancellable.");

    context.restart();
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().active_source_line != 0;
    },
        "The local calculation must reach its delay before testing unrelated session closure.");
    runner.closed_observer()(7);

    require(runner.snapshot().active(), "Closing an unrelated Minecraft connection must not stop local execution.");
    require(runner.stop() == "Local calculation stopped.", "Stop must identify the local run honestly.");

    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Stopped && network_accesses == 0, "Cancelled local work must not produce late values or network actions.");
}

void test_await_matching() {
    ScriptFileFixture fixture;
    fixture.write("await c2s 0x34 1000 slotId=5\nawait c2s 0x34 1000\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ProgramRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
        return ++sends;
    },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);
    auto observe = runner.observer();
    runner.run(7, 772, fixture.source);
    observe(7, slot_event());
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before delivering the next observation.");

    require(runner.status().contains("waiting at line 1"), "Packets before arming must not be retained as matches.");

    observe(8, slot_event());

    for (int type = 0; type < 10; ++type) {
        auto event = slot_event();
        event.sequence += type + 1;

        if (type == 0) {
            event.injected = true;
        }

        if (type == 1) {
            event.original.identifier = 1;
        }

        if (type == 2) {
            event.original.context.protocol_version = 771;
        }

        if (type == 3) {
            event.original.context.state = m1tmc::ProtocolState::Login;
        }

        if (type == 4) {
            event.original.context.direction = PacketDirection::ServerToClient;
        }

        if (type == 5) {
            event.original.payload[1] = std::byte{4};
        }

        if (type == 6) {
            event.original.payload.clear();
        }

        if (type == 7) {
            event.delivery = m1tmc::PlayPacketDelivery{123, true, ""};
        }

        if (type == 8) {
            event.decode_error = m1tmc::PacketValidationError::InvalidPacketData;
        }

        if (type == 9) {
            event.interception = m1tmc::PlayPacketInterception{123, "held", 1, 5};
        }

        observe(7, event);
    }

    require(runner.status().contains("waiting at line 1"), "Unrelated, injected and malformed events must not match.");

    auto match = slot_event();
    match.sequence += 11;
    observe(7, match);
    observe(7, match);

    require(sends == 0, "Matching must never send synchronously.");

    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "The second Await must arm after the first match.");

    require(runner.status().contains("waiting at line 2"), "One event must consume only one armed wait.");

    ++match.sequence;
    observe(7, match);

    require(sends == 0, "Second match must also defer sending.");

    context.run();

    require(sends == 1 && runner.status().contains("completed"), "Matches must resume once without stale timeout interference.");
}

void test_await_timeout_and_stop() {
    ScriptFileFixture fixture;
    fixture.write("await c2s 0x34 1 slotId=5\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ProgramRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
        return ++sends;
    },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);
    runner.run(7, 772, fixture.source);
    context.run();
    runner.observer()(7, slot_event());

    require(sends == 0 && runner.status().contains("timed out"), "Timeout must stop later steps and ignore late matches.");

    fixture.write("await c2s 0x34 1000\nsend c2s 0x34 0000");
    context.restart();
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "Await must be active before testing Stop.");
    runner.stop();
    runner.observer()(7, slot_event());
    runner.run(7, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return runner.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
    },
        "The restarted Await must arm before its observation.");

    require(runner.status().contains("waiting"), "Restart must ignore old cancellation callbacks.");

    runner.observer()(7, slot_event());
    context.run();

    require(sends == 1, "Only the restarted run may send.");

    context.restart();
    std::function<void(std::uint64_t, const m1tmc::PlayPacketEvent&)> observer;
    {
        ProgramRunner temporary(
            context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
                return ++sends;
            },
            [](string) {
            }, {}, {}, m1tmc::test::programs::play_session);
        observer = temporary.observer();
        temporary.run(7, 772, fixture.source);
        m1tmc::test::run_until(context, [&] {
            return temporary.snapshot().phase == m1tmc::ProgramPhase::AwaitingPacket;
        },
            "The temporary runner must arm Await before destruction.");
    }

    observer(7, slot_event());
    context.run();

    require(sends == 1, "Observers must be safe after runner destruction.");
}

void test_buffer_run() {
    boost::asio::io_context context;
    unsigned sends = 0;
    ProgramRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection) -> expected<uint64_t, string> {
            require(session == 7 && packet.payload == std::vector<std::byte>{std::byte{0}, std::byte{5}}, "Buffer execution must preserve the submitted packet and target session.");

            return ++sends;
        },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);

    require(runner.run(0, 772, "send c2s 0x34 0005").contains("compatible Minecraft connection"), "Packet-sending buffer runs must still require a connection.");
    require(runner.run(7, 772, "invalid").contains("Line 1"), "Buffer syntax errors must be rejected without sending.");

    string source = "send c2s 0x34 0005";

    require(runner.run(7, 772, source).contains("started"), "Valid buffer must start.");

    source = "send c2s 0x34 0000";

    require(runner.run(8, 772, source).contains("already running"), "A buffer run must not retarget an active script.");

    context.run();

    require(sends == 1 && runner.status().contains("completed"), "Buffer run must finish once.");
}

void test_runner() {
    ScriptFileFixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 1\nsend c2s 0x34 0000\n");
    boost::asio::io_context context;
    std::size_t sends = 0;
    std::vector<string> output;
    ProgramRunner runner(
        context,
        [&](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            require(
                session == 7 &&
                direction == PacketDirection::ClientToServer &&
                packet.identifier == 52,
                "Every step must target the explicitly bound session and direction."
            );

            ++sends;

            return 100 + sends;
        },
        [&](string line) {
            output.push_back(std::move(line));
        }, {}, {}, m1tmc::test::programs::play_session);

    require(m1tmc::load_program(fixture.path).has_value() && sends == 0, "Validation must have no network effects.");
    require(runner.run(7, 772, fixture.source).contains("started"), "Valid run must start.");
    require(runner.run(8, 772, fixture.source).contains("already running"), "Concurrent runs must be rejected.");

    context.run();

    require(sends == 2 && runner.status().contains("completed"), "Successful sequence must complete in order.");
    require(
        output.size() == 3 &&
        output[0].contains("101") &&
        output[1].contains("102") &&
        output[2].contains("acceptance is not confirmed"),
        "Logs must identify sends without claiming Minecraft acceptance."
    );

    fixture.write("send c2s 0x34 0005\nbad-command");

    require(runner.run(7, 772, fixture.source).contains("Line 2"), "The entire file must validate before a run starts.");
    require(sends == 2, "A later syntax error must not allow earlier sends.");
}

void test_stop_restart_and_rejection() {
    ScriptFileFixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 500\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ProgramRunner runner(context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
        return ++sends;
    },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);
    runner.run(2, 772, fixture.source);
    m1tmc::test::run_until(context, [&] {
        return sends != 0;
    },
        "The first send must be queued before testing Stop.");

    require(sends == 1, "First send must execute before the delayed steps.");
    require(runner.stop().contains("not undone"), "Stop must explain queued sends remain queued.");

    context.restart();
    context.run();

    require(sends == 1, "Cancellation must suppress pending callbacks.");

    runner.run(2, 772, fixture.source);
    runner.stop();
    fixture.write("send c2s 0x34 0000");
    runner.run(2, 772, fixture.source);
    context.restart();
    context.run();

    require(sends == 2, "A cancelled generation must not execute after restart.");

    fixture.write("send c2s 0x34 0005\nsend c2s 0x34 0000");
    context.restart();
    std::size_t attempts = 0;
    ProgramRunner failing(
        context,
        [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            ++attempts;

            return std::unexpected("Session closed");
        },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);
    failing.run(2, 772, fixture.source);
    context.run();

    require(attempts == 1 && failing.status().contains("failed at line 1"), "Rejected sends must stop all later steps.");

    context.restart();
    {
        ProgramRunner destroyed(
            context,
            [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
                ++attempts;

                return 1;
            },
            [](string) {
            }, {}, {}, m1tmc::test::programs::play_session);
        destroyed.run(2, 772, fixture.source);
    }

    context.run();

    require(attempts == 1, "Destroyed runners must not retain live command callbacks.");
}

void test_restart_from_send_callback() {
    boost::asio::io_context context;
    ProgramRunner* current = nullptr;
    std::vector<uint64_t> sessions;
    ProgramRunner runner(
        context,
        [&](uint64_t number, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            sessions.push_back(number);

            if (number == 1) {
                current->stop();

                require(current->run(2, 772, "send c2s 52 0002").contains("started"), "An explicit restart inside a send callback must bind the new session.");

                return std::unexpected("The previous session closed.");
            }

            return 102;
        },
        [](string) {
        }, {}, {}, m1tmc::test::programs::play_session);
    current = &runner;

    require(runner.run(1, 772, "send c2s 52 0001\nsend c2s 52 0003").contains("started"), "The original callback fixture must start.");

    context.run();

    require(
        sessions == std::vector<uint64_t>{1, 2} &&
        runner.status().contains("completed") &&
        runner.status().contains("queued=1"),
        "An old send result must not fail the new run or execute retired steps."
    );
}

void test_session_closure_cancels_pending_steps() {
    for (const string source :
        {"wait 1000\nsend c2s 52 0000", "await s2c 10 1000\nsend c2s 52 0000", "packet slot c2s 52 0000\nreplace-next slot 1000\nsend slot"}) {
        boost::asio::io_context context;
        unsigned sends = 0;
        unsigned messages = 0;
        ReplacementCompletion completion;
        ProgramRunner runner(
            context, [&](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
                return ++sends;
            },
            [&](string line) {
                if (line.contains("session closed")) {
                    ++messages;
                }

            },
            [&](uint64_t, const m1tmc::PacketReplacementRequest&, PacketDirection, uint64_t, ReplacementCompletion done, m1tmc::ExecutionPermission) -> expected<void, string> {
                completion = std::move(done);

                return {};
            },
            [](uint64_t) {
            }, m1tmc::test::programs::play_session);

        require(runner.run(7, 772, source).contains("started"), "Closure fixture must start with a pending wait.");

        m1tmc::test::run_until(context, [&] {
            return runner.snapshot().active_source_line != 0;
        },
            "The closure fixture must enter its pending operation before session closure.");
        const auto closed = runner.closed_observer();
        closed(8);

        require(!runner.status().contains("session closed"), "Another session's closure must not stop the selected script.");

        closed(7);
        closed(7);

        if (completion) {
            completion(42);
        }

        context.restart();
        context.run();

        require(
            sends == 0 &&
            messages == 1 &&
            runner.status().contains("session closed"),
            "Closure must cancel every pending wait and ignore stale replacement completions once."
        );
    }
}

void test_restart_from_output_callback() {
    boost::asio::io_context context;
    ProgramRunner* current = nullptr;
    std::vector<uint64_t> sessions;
    bool restarted = false;
    ProgramRunner runner(
        context,
        [&](uint64_t number, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            sessions.push_back(number);

            return 100 + number;
        },
        [&](string line) {
            if (!restarted && line.contains("send 101")) {
                restarted = true;
                current->stop();

                require(current->run(2, 772, "send c2s 52 0002").contains("started"), "An output callback may explicitly restart on another session.");
            }
        }, {}, {}, m1tmc::test::programs::play_session);
    current = &runner;
    runner.run(1, 772, "send c2s 52 0001\nsend c2s 52 0003");
    m1tmc::test::run_until(context, [&] {
        return sessions.size() >= 2;
    },
        "The restarted run must queue its first send before the deadline.");

    require(sessions == std::vector<uint64_t>{1, 2}, "Output from an old run must not overwrite or delay the new run's scheduled first step.");

    context.restart();
    context.run();

    require(runner.status().contains("completed") && runner.status().contains("queued=1"), "The restarted script must retain only its own results.");
}

void test_destroy_from_send_callback() {
    boost::asio::io_context context;
    std::unique_ptr<ProgramRunner> runner;
    auto owner = std::make_shared<int>(42);
    const std::weak_ptr<int> lifetime = owner;
    unsigned sends = 0;
    runner = std::make_unique<ProgramRunner>(
        context,
        [owner, lifetime, &runner, &sends](uint64_t, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            const auto saved_lifetime = lifetime;
            auto* saved_sends = &sends;
            ++*saved_sends;
            runner.reset();

            require(!saved_lifetime.expired(), "Destroying the runner must retain the currently executing send callback's captures until return.");

            return 101;
        },
        [](string) {
        }, ProgramRunner::Replace{}, ProgramRunner::CancelReplacement{}, play_session);
    const auto observe = runner->observer();
    const auto closed = runner->closed_observer();
    runner->run(7, 772, "send c2s 52 0001\nsend c2s 52 0002");
    owner.reset();
    context.run();
    observe(7, {});
    closed(7);

    require(
        !runner &&
        sends == 1 &&
        lifetime.expired(),
        "Destroyed runners must release active callbacks and leave retained observers harmless."
    );
}

}
