// SPDX-License-Identifier: MPL-2.0

#include "ProgramTestSupport.hpp"
#include "control/ProgramEvents.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"

namespace m1tmc::test::programs {

void test_function_packets() {
    using namespace std::chrono_literals;
    boost::asio::io_context context;
    PlayPacketEventSource source;
    SessionSnapshot session{7, ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;

    std::vector<unsigned> sent;
    ProgramRunner runner(context, [&](auto number, const auto& packet, auto direction) -> expected<uint64_t, string> {
        require(number == 7 && direction == PacketDirection::ClientToServer && packet.identifier == 52, "Keep the original writer binding.");
        sent.push_back(std::to_integer<unsigned>(packet.payload.at(1)));
        return sent.size();
    }, {}, {}, {}, [&](auto) { return session; });

    const string program = R"(function forward() -> number
    packet slot c2s 52 0000
    await-packet next c2s 52 1000
    capture selected slotId
    set-value slot slotId selected
    send slot
    return next.fields.slotId
end
packet slot c2s 52 0002
show forward() + forward()
send slot
)";

    require(!runner.run(0, 772, program).contains("started"), "A nested packet operation requires a live connection.");
    const auto started = runner.run(7, 772, program);
    require(runner.snapshot().active(), started);

    for (unsigned value : {4u, 5u}) {
        context.run_for(150ms);
        require(runner.phase() == ProgramPhase::AwaitingPacket && runner.snapshot().active_source_line == 3, runner.status());

        auto packet = source.make_received_event({52, {std::byte{0}, static_cast<std::byte>(value)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
        packet.protocol_generation = session.protocol_generation;
        runner.observer()(7, packet);
    }

    context.run_for(1s);
    const auto result = runner.snapshot();
    require(
        result.phase == ProgramPhase::Completed &&
        result.shown_values->at(10)->value == 9 &&
        sent == std::vector<unsigned>{4, 5, 2} &&
        result.unconfirmed == 3,
        "Packet waits must resume each operand once, preserving independent matched inputs and packet templates. " + result.message
    );

    context.restart();
    runner.run(7, 772, "function next() -> number\nawait c2s 52 5\nreturn 1\nend\nshow next()");
    context.run_for(100ms);
    require(runner.phase() == ProgramPhase::TimedOut && runner.snapshot().failure_source_line == 2, "A timeout must stop the suspended expression at the await line.");

    context.restart();
    runner.run(7, 772, program);
    context.poll();
    ++session.protocol_generation;
    auto stale = source.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
    stale.protocol_generation = 3;
    runner.observer()(7, stale);
    context.run_for(100ms);
    require(runner.phase() == ProgramPhase::Failed && sent.size() == 3, "A stale session cannot resume the function or enqueue a packet.");
}

void test_event_cooldown() {
    using namespace std::chrono_literals;
    using Clock = ProgramEvents::Clock;

    const auto timer = parse_program("every 10ms limit 2 cooldown 20ms\nshow event.tick\nend");
    require(timer.has_value(), "The timer must declare a finite invocation policy.");

    const auto start = Clock::now();
    ProgramEvents events(*timer);
    const auto due = events.poll(start);
    events.poll(due);
    const auto first = events.next();

    require(first && first->tick == 1, "The first tick must start one invocation.");
    events.started(*first);
    events.busy = false;

    const auto eligible = first->arrival + 20ms;
    events.poll(eligible - Clock::duration{1});
    require(!events.next() && events.stats.front().cooldown == 1, "A candidate one clock tick before the boundary must be skipped.");

    events.poll(eligible);
    const auto second = events.next();

    require(second && second->tick == 3, "The boundary must admit a new tick without replaying the skipped one.");
    events.started(*second);
    events.busy = false;
    events.poll(eligible + 20ms);

    require(events.finished() && !events.next() && events.stats.front().invoked == 2, "Expiry must not reactivate an exhausted handler.");
}

void test_event_programs() {
    using namespace std::chrono_literals;
    const string program = R"(input amount number
function add(a: number, b: number) -> number
    return a + b
end
state received = 0
state sent = 0

on packet clientbound
    let increment = amount
    received = add(received, increment)
end

on packet serverbound id 52 as slot when slot.id == 52
    let increment = amount
    sent = sent + increment
end

every 60ms limit 1
    show {
        received: received,
        sent: sent
    }
    received = 0
    sent = 0
end
)";

    const auto parsed = parse_program(program);
    require(parsed && parsed->handlers.size() == 3, parsed ? "Expected three handlers." : parsed.error());
    require(!parse_program("every 1s\nlet local = 1\nend\nevery 2s\nshow local\nend"), "Handler locals must be lexical.");
    require(!parse_program("every 0s\nshow 1\nend"), "A timer must advance.");
    require(!parse_program("on packet any in login\nsend c2s 52 0001\nend"), "Non-Play handlers cannot send.");
    require(!parse_program("on packet any\nintercept c2s 52 500 as p drop\nend"), "Inline interception remains a standalone rule.");

    boost::asio::io_context context;
    PlayPacketEventSource source;
    SessionSnapshot session{7, ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;
    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional{session}; });
    const auto publish = [&](unsigned value, PacketDirection direction = PacketDirection::ClientToServer) {
        const auto id = direction == PacketDirection::ClientToServer ? 52 : 65535;
        auto event = source.make_received_event({id, {std::byte{0}, static_cast<std::byte>(value)}}, {772, ProtocolState::Play, direction});
        event.protocol_generation = session.protocol_generation;
        runner.observer()(7, event);
    };

    session.ready = false;
    session.encrypted = false;
    const auto observing = runner.run(7, 772, "on packet any limit 1\nshow event.id\nend");
    require(runner.snapshot().active(), observing);
    publish(1);
    context.run();

    require(runner.snapshot().phase == ProgramPhase::Completed && runner.snapshot().shown_values->at(2)->value == 52,
        "An inspected Play session can supply observations without declaring storage or authorizing sends.");

    for (const auto* command : {"send c2s 52 0001", "await c2s 52 1000"}) {
        const auto source_text = string("on packet any\n") + command + "\nend";
        require(parse_program(source_text).has_value(), "The protected operation must be a valid Play command.");
        require(!runner.run(7, 772, source_text).contains("started"), "Observation access cannot authorize sending or a live packet wait.");
    }

    session.ready = true;
    session.encrypted = true;
    context.restart();

    const auto listener = runner.run(7, 772, "input offset number = 10\non packet serverbound limit 2\nshow event.payload[1] + offset\nend");
    require(runner.snapshot().active(), listener);
    publish(4);
    context.poll();
    const auto first = runner.snapshot();
    require(first.active() && first.output && first.output->entries.size() == 1 && first.output->entries.front()->value == 14,
        "An active listener exposes each completed Show with its declared default.");
    if (context.stopped()) {
        context.restart();
    }
    publish(5);
    context.run_for(150ms);
    const auto second = runner.snapshot();
    require(second.phase == ProgramPhase::Completed && second.output && second.output->entries.size() == 2 &&
        second.output->entries.front() == first.output->entries.front() && second.output->entries.back()->value == 15 &&
        first.output->entries.size() == 1, "Retain ordered listener output without changing older snapshots.");
    context.restart();

    ProgramAccess access;
    access.observe_expressions = true;
    const auto traced = runner.run(7, 772, R"(function twice(x: number) -> number
    return x * 2
end
state total = 0
on packet serverbound limit 36 when event.payload[1] > 0
    for each n in [1,2] limit 2
        if n == 1
            total = total + twice(n)
        else
            total = total + twice(n)
        end
    end
    show total
end
)", nullptr, {}, {}, access);
    require(runner.snapshot().active(), traced);
    publish(0);
    publish(1);
    context.poll();
    const auto pinned = runner.snapshot();
    require(pinned.trace && pinned.trace->finished && pinned.trace->handler == 5 && pinned.trace->invocation == 2 &&
        pinned.previous_traces.size() == 1 && pinned.handlers.front().filtered == 1, "Filtered candidates must not displace a completed invocation.");
    const auto& visits = pinned.trace->visits;
    std::vector<std::size_t> calls;
    std::vector<std::size_t> iterations;
    std::vector<std::size_t> skipped;
    for (const auto& visit : visits) {
        if (visit.line == 2) {
            calls.push_back(visit.caller);
        }
        if (visit.line == 7) {
            iterations.push_back(visit.iteration);
            skipped.push_back(visit.skip_begin);
        }
    }
    require(calls.size() == 2 && calls.front() && calls.front() != calls.back() &&
        iterations == std::vector<std::size_t>{1, 2} && skipped == std::vector<std::size_t>{10, 8},
        "Two calls, both loop iterations and the untaken lines must remain distinct.");
    for (unsigned index = 2; index <= 36; ++index) {
        if (context.stopped()) {
            context.restart();
        }
        publish(1);
        context.poll();
    }
    const auto history = runner.snapshot();
    require(history.phase == ProgramPhase::Completed && history.previous_traces.size() == 31 &&
        history.previous_traces.front()->invocation == 6 && history.trace->invocation == 37 &&
        history.trace->entries.back().value == 216 && pinned.trace->entries.back().value == 6 &&
        history.output->entries.size() + history.output->omitted == 36,
        "Eviction must leave published values immutable and emit only the authored results.");
    context.restart();

    const auto enabled = runner.run(7, 772, program, nullptr, {}, {{"amount", 2}});
    require(runner.snapshot().active(), enabled);

    publish(3, PacketDirection::ServerToClient);
    publish(1);
    publish(2);
    context.run_for(150ms);

    const auto result = runner.snapshot();
    require(result.shown_values && result.shown_values->contains(19), runner.status());
    require(result.shown_values->at(19)->value == nlohmann::json{{"received", 2}, {"sent", 4}}, "Timer must see committed state from both directions.");
    require(result.session_values && result.session_values->size() == 2 && result.session_values->at("state:received").at("value") == 0,
        "Only shared state survives the timer invocation.");

    runner.stop();
    const string overload = R"(state last = 0
on packet serverbound policy skip
    wait 30
end
on packet serverbound policy latest
    last = event.payload[1]
end
on packet serverbound policy queue cooldown 1s
    show event.id
end
)";

    runner.run(7, 772, overload);
    publish(1);
    publish(2);
    publish(3);
    const auto waiting = runner.snapshot();
    require(waiting.handlers.size() == 3 && waiting.handlers[1].pending == 1 && waiting.handlers[1].dropped == 2, runner.status());

    context.restart();
    context.run_for(120ms);
    const auto counts = runner.snapshot();

    require(counts.handlers[0].skipped == 2 && counts.handlers[2].cooldown == 2 && counts.handlers[2].invoked == 1, runner.status());
    require(counts.session_values && counts.session_values->at("state:last").at("value") == 3, "Latest-only must replace pending events with owned observations.");

    for (unsigned i = 0; i < 80; ++i) {
        publish(1);
    }

    runner.stop();
    require(!runner.snapshot().handlers[1].pending, "Stop clears pending events.");

    runner.run(7, 772, "state n = 0\non packet serverbound\nn = n + 1\nwait 100\nend");
    for (unsigned i = 0; i < 80; ++i) {
        publish(1);
    }

    const auto full = runner.snapshot();
    require(full.handlers[0].pending == 64 && full.handlers[0].dropped == 16, "The bounded FIFO must count overflow.");
    context.restart();
    context.run_for(30ms);
    runner.stop();
    require(runner.snapshot().session_values->at("state:n").at("value") == 0, "Cancellation must not commit an unfinished assignment.");

    runner.run(7, 772, "state n = 10\non packet serverbound\nn = n + 1\nlet invalid = 1 / (n - 11)\nend");
    publish(1);
    context.restart();
    context.run_for(100ms);
    const auto failed = runner.snapshot();
    require(failed.phase == ProgramPhase::Failed && failed.failure_source_line == 4 && failed.session_values->at("state:n").at("value") == 10,
        "Re-enabling starts fresh and failed work preserves the last commit.");

    runner.run(7, 772, "on packet any\nwait 1000\nend");
    ProgramRunner independent(context, {}, {});
    independent.run(0, 772, "every 5ms limit 1\nshow 123\nend");
    publish(2);
    context.restart();
    context.run_for(50ms);
    require(independent.phase() == ProgramPhase::Completed && runner.snapshot().active(), "Another program can finish during a wait.");

    ++session.protocol_generation;
    context.run_for(160ms);
    require(runner.phase() == ProgramPhase::Failed, "Changing generation stops a subscription during a wait.");

    const auto packet = *decode_minecraft_packet(*encode_handshake_packet({772, "example", 25565, HandshakeIntent::Status}));

    for (const unsigned advance : {1, 2}) {
        session.state = ProtocolState::Handshake;
        session.protocol_generation = 0;
        session.ready = false;
        session.encrypted = false;
        runner.run(7, 772, "on packet serverbound in handshake\nshow event.id\nend");
        auto input = source.make_received_event(packet, {772, ProtocolState::Handshake, PacketDirection::ClientToServer});
        input.protocol_generation = 0;
        runner.observer()(7, input);
        session.state = ProtocolState::Status;
        session.protocol_generation = advance;
        context.restart();
        context.run_for(150ms);

        if (advance == 1) {
            require(runner.phase() == ProgramPhase::Completed && runner.snapshot().handlers.front().invoked == 1, runner.status());
        } else {
            require(runner.phase() == ProgramPhase::Failed && !runner.snapshot().shown_values, "An owned Handshake cannot cross more than one generation.");
        }
    }
}

void test_entity_programs() {
    using namespace std::chrono_literals;
    boost::asio::io_context context;
    PlayPacketEventSource source;
    SessionSnapshot session{7, ProtocolState::Play, 772, true, true};
    session.identity = source.identity();
    session.protocol_generation = 3;
    EntityRecord entity;
    entity.id = 42;
    entity.generation = 1;
    entity.protocol = 772;
    entity.world = 2;
    entity.uuid = "12345678-1234-1234-1234-123456789abc";
    size_t matches = 0;

    ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional{session}; }, [&](auto, auto) { return std::optional{entity}; }, {}, {},
        [&](auto, auto filter, auto scope) {
            EntitySnapshot view;
            view.enabled = true;
            view.session = session.identity;
            view.protocol_generation = session.protocol_generation;
            view.matches = matches;
            view.entries.push_back(entity);
            require(filter == "id:42" || (filter == "uuid:" + *entity.uuid && !scope.empty()), "Use the server-scoped tracker for persistent targets.");
            return view;
        });

    const auto move = [&](double x) {
        auto event = source.make_received_event({65535, {}}, {772, ProtocolState::Play, PacketDirection::ServerToClient});
        event.protocol_generation = session.protocol_generation;
        EntityPosition position;
        position.x = x;
        position.sequence = event.sequence;
        entity.position = position;
        auto batch = std::make_shared<EntitySpatialBatch>();
        batch->world = entity.world;
        batch->dimension = "overworld";
        batch->changes.push_back({entity.id, entity.generation, false, position, true});
        event.entities = batch;
        runner.observer()(7, event);
        context.restart();
        context.run_for(25ms);
    };

    const auto message = runner.run(7, 772, R"script(on entity position target persistent_entity("example.org", 25565, "12345678-1234-1234-1234-123456789abc")
    show entity_state(event.entity)
end
on region {"event":"enter","dimension":"overworld","minimum":[0,0,0],"maximum":[5,5,5],"localPlayer":false} target 42
    show event.position
end
on entity position target select_entity("id:42")
    show event.entity
end
)script");
    require(runner.snapshot().active(), message);
    move(-1);
    require(runner.status().contains("unavailable"), runner.status());
    matches = 2;
    move(-2);
    require(runner.status().contains("Ambiguous"), runner.status());
    matches = 1;
    move(1);

    const auto view = runner.snapshot();
    require(view.handlers[0].invoked == 1 && view.handlers[1].invoked == 1 && view.handlers[2].invoked == 1, runner.status());
    const auto reference = view.shown_values->at(8)->value;
    require(view.shown_values->at(2)->value.at("position").at(0) == 1 && reference.at("lifetime") == "1", "Snapshots and references have different identities.");

    ++entity.generation;
    move(2);
    require(runner.snapshot().shown_values->at(8)->value.at("lifetime") == "2" && view.shown_values->at(2)->value.at("position").at(0) == 1,
        "Fresh resolution follows the UUID while earlier observations remain immutable.");
    runner.stop();

    runner.run(7, 772, "input ref object\non entity position target ref\nshow event\nend", nullptr, {}, {{"ref", reference}});
    move(3);
    require(runner.phase() == ProgramPhase::Failed, "Reusing an ID must not rebind the original live reference.");
}

void test_packet_event_state() {
    using nlohmann::json;
    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = events.identity();
    session.protocol_generation = 3;
    unsigned sends = 0;
    ProgramRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const string source = "protocol 772\nstate count = 0\nstate id = 0\non packet serverbound as packet\n"
                          "count = count + 1\nid = packet.id\nend\n";

    require(parse_program(source).has_value(), "Observation-only handlers must validate without a send or a future Await.");

    runner.run(7, 772, source);
    context.poll();
    require(runner.snapshot().active() && runner.snapshot().handlers.front().invoked == 0, "Enabling a listener must not invent an observation.");
    runner.stop();
    context.restart();

    m1tmc::ProgramEventInvocation input{
        std::make_shared<m1tmc::ProgramEventState>(),
        events.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer})
    };
    input.packet.protocol_generation = 3;

    const auto enabled = runner.snapshot().run_id;

    for (const auto* command : {"send c2s 52 0000", "await c2s 52 1000"}) {
        const auto handler = string("on packet serverbound\n") + command + "\nend";
        const auto message = runner.run(7, 772, handler, &input);

        require(message.contains("observation handler") && runner.snapshot().run_id == enabled, "Supplied evidence cannot authorize live packet work.");
    }

    for (unsigned count = 1; count <= 2; ++count) {
        const auto before = runner.snapshot().run_id;
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == before + 1 && runner.snapshot().active(), "Each accepted invocation must receive an independent finite execution identity.");

        context.restart();
        context.run();
        const auto view = runner.snapshot();

        require(
            view.phase == m1tmc::ProgramPhase::Completed &&
            view.session_values &&
            view.session_values->at("state:count").at("value") == count &&
            view.session_values->at("state:id").at("value") == 52 &&
            sends == 0,
            "Session state must commit native updates across event invocations while packet inputs remain ephemeral."
        );
    }

    auto injected = input;
    injected.packet = events.make_injected_event({52, {std::byte{0}, std::byte{1}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer});
    injected.packet.protocol_generation = 3;
    const auto before = runner.snapshot().run_id;
    runner.run(7, 772, source, &injected);

    require(runner.snapshot().run_id == before, "The real event source's injection provenance must fail the invocation boundary.");

    auto lost = input;
    lost.state = std::make_shared<m1tmc::ProgramEventState>();
    lost.packet.dropped_events_before = 1;
    runner.run(7, 772, source, &lost);

    require(!lost.state->available() && runner.snapshot().run_id == before, "Reported input loss must invalidate the event-state lifetime before any invocation is accepted.");

    runner.closed_observer()(7);

    require(!input.state->available(), "Session closure must invalidate state even between completed invocations.");

    runner.run(7, 772, source, &input);

    require(runner.snapshot().run_id == before, "A closed scope must not resume on an old packet.");

    input.state = std::make_shared<m1tmc::ProgramEventState>();
    runner.run(7, 772, source, &input);
    runner.stop();
    context.restart();
    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Stopped && !input.state->available(), "Stop must cancel accepted pending steps and invalidate their session-state scope.");

    input.state = std::make_shared<m1tmc::ProgramEventState>();
    runner.run(7, 772, source, &input);
    ++session.protocol_generation;
    context.restart();
    context.run();

    require(runner.snapshot().phase == m1tmc::ProgramPhase::Failed && !input.state->available(), "A generation change must fail before committing event state.");

    session.protocol_generation = 3;
    input.state = std::make_shared<m1tmc::ProgramEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto committed = runner.snapshot().session_values;
    runner.run(7, 772, source, &input);
    context.restart();

    while (runner.snapshot().active() && runner.snapshot().source_line != 6) {
        require(context.run_one() == 1, "The retained-state fixture must advance through the final assignment.");
    }

    require(runner.snapshot().active(), "State changes must remain uncommitted until the completion boundary.");

    input.state->invalidate();
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ProgramPhase::Failed &&
        runner.snapshot().session_values == committed &&
        committed->at("state:count").at("value") == 1,
        "Disarm immediately before completion must preserve the last immutable commit and reject later steps and state commits."
    );

    input.state = std::make_shared<m1tmc::ProgramEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto cached_run = runner.snapshot().run_id;
    runner.run(7, 772, source + "\n", &input);

    require(runner.snapshot().run_id == cached_run && !input.state->available(), "A cached event program must never permit a different reviewed source to reuse retained state.");

    for (const auto* forbidden : {"send c2s 52 0000", "await c2s 52 1000", "packet original c2s 52 0000"}) {
        const auto early = string("on packet serverbound in handshake\n") + forbidden + "\nend";
        require(!parse_program(early), "Early protocol observations must reject Play packet operations.");
    }
}

void test_handshake_packet_handlers() {
    using m1tmc::ProtocolState;

    for (unsigned variant = 0; variant < 7; ++variant) {
        boost::asio::io_context context;
        m1tmc::PlayPacketEventSource events;
        m1tmc::SessionSnapshot session{7, variant == 1 ? ProtocolState::Login : ProtocolState::Status, 772, false, false};
        session.identity = events.identity();
        session.protocol_generation = 1;
        unsigned sends = 0;
        ProgramRunner runner(
            context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
                return ++sends;
            },
            {}, {}, {}, [&](auto) {
                return std::optional{session};
            });
        const auto packet = *m1tmc::decode_minecraft_packet(
            *m1tmc::encode_handshake_packet({772, "example", 25565, variant == 1 ? m1tmc::HandshakeIntent::Login : m1tmc::HandshakeIntent::Status}));
        m1tmc::ProgramEventInvocation input{
            std::make_shared<m1tmc::ProgramEventState>(),
            events.make_received_event(packet, {772, ProtocolState::Handshake, PacketDirection::ClientToServer})
        };
        input.packet.protocol_generation = 0;
        const string source = "protocol 772\nstate phase = \"\"\non packet serverbound in handshake as packet\nphase = packet.state\nend\n";
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == 1, "An owned Handshake packet must be accepted after the same live session advances once to Status or Login.");

        switch (variant) {
        case 0:
        case 1:
            break;
        case 2:
            runner.stop();
            break;
        case 3:
            input.state->invalidate();
            break;
        case 4:
            runner.closed_observer()(7);
            break;
        case 5:
            session.identity = "replacement";
            break;
        case 6:
            ++session.protocol_generation;
            break;
        }

        context.run();
        const auto view = runner.snapshot();

        if (variant <= 1) {
            require(
                view.phase == m1tmc::ProgramPhase::Completed &&
                view.session_values &&
                view.session_values->at("state:phase").at("value") == "handshake",
                "Native values must retain the observed Handshake state rather than substituting its successor state."
            );

        } else {
            require(
                !view.session_values &&
                !input.state->available() &&
                !view.active(),
                "Stop, Disarm, close, replacement and further generation changes must prevent stale observation commits."
            );
        }

        require(sends == 0, "The owned-observation exception must never send packets.");
    }
}

void test_owned_login_packet_handlers() {
    using m1tmc::ProtocolState;

    for (unsigned variant = 0; variant < 6; ++variant) {
        boost::asio::io_context context;
        m1tmc::PlayPacketEventSource events;
        const auto protocol = variant == 1 ? 47 : 772;
        m1tmc::SessionSnapshot session{7, variant == 1 ? ProtocolState::Play : ProtocolState::Configuration, protocol, false, false};
        session.identity = events.identity();
        session.protocol_generation = 2;
        ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
        m1tmc::ProgramEventInvocation input{
            std::make_shared<m1tmc::ProgramEventState>(),
            events.make_received_event({127, {std::byte{9}}}, {protocol, ProtocolState::Login, PacketDirection::ServerToClient})
        };
        input.packet.protocol_generation = 1;
        const string source = "protocol " + std::to_string(protocol) + "\nstate phase = \"\"\non packet clientbound in login as packet\nphase = packet.state\nend\n";
        runner.run(7, protocol, source, &input);

        require(runner.snapshot().run_id == 1, "Owned Login packets must be accepted in the immediate live Configuration or legacy Play successor.");

        if (variant == 2) {
            input.state->invalidate();
        } else if (variant == 3) {
            runner.closed_observer()(7);
        } else if (variant == 4) {
            ++session.protocol_generation;
        } else if (variant == 5) {
            runner.stop();
        }

        context.run();

        if (variant < 2) {
            require(runner.snapshot().phase == m1tmc::ProgramPhase::Completed && runner.snapshot().session_values->at("state:phase").at("value") == "login", "Deferred native processing must retain the Login packet's original state.");

        } else {
            require(
                !runner.snapshot().active() &&
                !runner.snapshot().session_values &&
                !input.state->available(),
                "Stop, Disarm, disconnect and incompatible later generations must prevent stale Login commits."
            );
        }
    }
}

void test_configuration_packet_handlers() {
    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Configuration, 772, false, false};
    session.identity = events.identity();
    session.protocol_generation = 3;
    unsigned sends = 0;
    ProgramRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const auto handler = [](const string& phase) {
        return "protocol 772\nstate phase = \"\"\nstate first = 0\non packet any in " + phase + " as packet\nphase = packet.state\nfirst = packet.payload[0]\nend\n";
    };
    const auto source = handler("configuration");

    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        m1tmc::ProgramEventInvocation input{
            std::make_shared<m1tmc::ProgramEventState>(),
            events.make_received_event({32767, {std::byte{9}}}, {772, session.state, direction})
        };
        input.packet.protocol_generation = 3;
        const auto before = runner.snapshot().run_id;
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == before + 1, "Configuration events must be executable without encrypted Play readiness.");

        context.restart();
        context.run();
        const auto view = runner.snapshot();

        require(
            view.phase == m1tmc::ProgramPhase::Completed &&
            view.session_values->at("state:phase").at("value") == "configuration" &&
            view.session_values->at("state:first").at("value") == 9 &&
            sends == 0,
            "Non-Play event handlers must execute real native metadata/raw access without forwarding operations."
        );

        input.state = std::make_shared<m1tmc::ProgramEventState>();
        runner.run(7, 772, source, &input);
        session.state = m1tmc::ProtocolState::Play;
        ++session.protocol_generation;
        context.restart();
        context.run();

        require(runner.snapshot().phase == m1tmc::ProgramPhase::Failed && !input.state->available(), "A state transition must prevent stale Configuration state commits.");

        session.state = m1tmc::ProtocolState::Configuration;
        session.protocol_generation = 3;
        const auto accepted = runner.snapshot().run_id;
        runner.run(7, 772, "protocol 772\nsend c2s 52 0000\n", &input);

        require(runner.snapshot().run_id == accepted && sends == 0, "The non-Play exception must never permit transmission scripts.");

        input.state = std::make_shared<m1tmc::ProgramEventState>();
        input.packet.original.context.state = m1tmc::ProtocolState::Login;
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == accepted, "A wrong-state packet must never enter a Configuration handler.");

        session.state = m1tmc::ProtocolState::Login;
        input.state = std::make_shared<m1tmc::ProgramEventState>();
        runner.run(7, 772, handler("login"), &input);
        context.restart();
        context.run();

        require(
            runner.snapshot().run_id == accepted + 1 &&
            runner.snapshot().phase == m1tmc::ProgramPhase::Completed &&
            runner.snapshot().session_values->at("state:phase").at("value") == "login",
            "Unknown Login layouts must now support observation-only native metadata and raw access."
        );

        session.state = m1tmc::ProtocolState::Configuration;
        input.packet.original.context.state = session.state;
        input.state = std::make_shared<m1tmc::ProgramEventState>();
        runner.run(7, 772, source, &input);
        runner.closed_observer()(7);
        context.restart();
        context.run();

        require(runner.snapshot().phase == m1tmc::ProgramPhase::Failed && !input.state->available(), "Disconnect must cancel Configuration work and invalidate retained state.");

        input.state = std::make_shared<m1tmc::ProgramEventState>();
        runner.run(7, 772, source, &input);
        runner.stop();
        context.restart();
        context.run();

        require(
            runner.snapshot().phase == m1tmc::ProgramPhase::Stopped &&
            !input.state->available() &&
            sends == 0,
            "Stop must cancel Configuration invocations without forwarding traffic or committing state."
        );
    }
}

}
