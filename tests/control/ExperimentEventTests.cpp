// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"

namespace m1tmc::test::experiments {

void test_packet_event_state() {
    using nlohmann::json;
    boost::asio::io_context context;
    m1tmc::PlayPacketEventSource events;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = events.identity();
    session.protocol_generation = 3;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const string source = "protocol 772\nevent-packet packet\ninitialize-state count number 0\n"
                          "store count number {\"operation\":\"add\",\"inputs\":[{\"state\":\"count\",\"type\":\"number\"},1]}\n"
                          "store id number {\"get\":\"/id\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";

    require(parse_experiment_script(source).has_value(), "Observation-only handlers must validate without a send or a future Await.");

    runner.run(7, 772, source);

    require(runner.snapshot().run_id == 0, "Manual execution without an actual event must fail before acceptance.");

    m1tmc::ExperimentEventInvocation input{
        std::make_shared<m1tmc::ExperimentEventState>(),
        events.make_received_event({52, {std::byte{0}, std::byte{5}}}, {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer})
    };
    input.packet.protocol_generation = 3;

    for (unsigned count = 1; count <= 2; ++count) {
        const auto before = runner.snapshot().run_id;
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == before + 1 && runner.snapshot().active(), "Each accepted invocation must receive an independent finite execution identity.");

        context.restart();
        context.run();
        const auto view = runner.snapshot();

        require(
            view.phase == m1tmc::ExperimentPhase::Completed &&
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
    lost.state = std::make_shared<m1tmc::ExperimentEventState>();
    lost.packet.dropped_events_before = 1;
    runner.run(7, 772, source, &lost);

    require(!lost.state->available() && runner.snapshot().run_id == before, "Reported input loss must invalidate the event-state lifetime before any invocation is accepted.");

    runner.closed_observer()(7);

    require(!input.state->available(), "Session closure must invalidate state even between completed invocations.");

    runner.run(7, 772, source, &input);

    require(runner.snapshot().run_id == before, "A closed scope must not resume on an old packet.");

    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    runner.stop();
    context.restart();
    context.run();

    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped && !input.state->available(), "Stop must cancel accepted pending steps and invalidate their session-state scope.");

    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    ++session.protocol_generation;
    context.restart();
    context.run();

    require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(), "A generation change must fail before committing event state.");

    session.protocol_generation = 3;
    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto committed = runner.snapshot().session_values;
    runner.run(7, 772, source, &input);
    context.restart();

    for (unsigned step = 0; step < 3; ++step) {
        require(context.run_one() == 1, "The retained-state fixture must advance each native step before completion.");
    }

    require(runner.snapshot().active(), "State changes must remain uncommitted until the completion boundary.");

    input.state->invalidate();
    context.run();

    require(
        runner.snapshot().phase == m1tmc::ExperimentPhase::Failed &&
        runner.snapshot().session_values == committed &&
        committed->at("state:count").at("value") == 1,
        "Disarm immediately before completion must preserve the last immutable commit and reject later steps and state commits."
    );

    input.state = std::make_shared<m1tmc::ExperimentEventState>();
    runner.run(7, 772, source, &input);
    context.restart();
    context.run();
    const auto cached_run = runner.snapshot().run_id;
    runner.run(7, 772, source + "store extra number 1\n", &input);

    require(runner.snapshot().run_id == cached_run && !input.state->available(), "A cached event program must never permit a different reviewed source to reuse retained state.");

    for (const auto* forbidden : {"send c2s 52 0000", "await c2s 52 1000", "packet original c2s 52 0000"}) {
        require(!parse_experiment_script(source + forbidden), "Packet handlers must reject all unsupported transmission and Await operations during whole-script preflight.");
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
        ExperimentRunner runner(
            context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
                return ++sends;
            },
            {}, {}, {}, [&](auto) {
                return std::optional{session};
            });
        const auto packet = *m1tmc::decode_minecraft_packet(
            *m1tmc::encode_handshake_packet({772, "example", 25565, variant == 1 ? m1tmc::HandshakeIntent::Login : m1tmc::HandshakeIntent::Status}));
        m1tmc::ExperimentEventInvocation input{
            std::make_shared<m1tmc::ExperimentEventState>(),
            events.make_received_event(packet, {772, ProtocolState::Handshake, PacketDirection::ClientToServer})
        };
        input.packet.protocol_generation = 0;
        const string source = "protocol 772\nevent-packet packet\n"
                              "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n";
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
                view.phase == m1tmc::ExperimentPhase::Completed &&
                view.session_values &&
                view.session_values->at("state:state").at("value") == "handshake",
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
        ExperimentRunner runner(context, {}, {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
        m1tmc::ExperimentEventInvocation input{
            std::make_shared<m1tmc::ExperimentEventState>(),
            events.make_received_event({127, {std::byte{9}}}, {protocol, ProtocolState::Login, PacketDirection::ServerToClient})
        };
        input.packet.protocol_generation = 1;
        const string source = "protocol " + std::to_string(protocol) +
                              "\nevent-packet packet\n"
                              "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n";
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
            require(runner.snapshot().phase == m1tmc::ExperimentPhase::Completed && runner.snapshot().session_values->at("state:state").at("value") == "login", "Deferred native processing must retain the Login packet's original state.");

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
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        });
    const string source = "protocol 772\nevent-packet packet\n"
                          "store state string {\"get\":\"/state\",\"type\":\"string\",\"input\":{\"packet\":\"packet\"}}\n"
                          "store first number {\"get\":\"/payload/0\",\"type\":\"number\",\"input\":{\"packet\":\"packet\"}}\n";

    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        m1tmc::ExperimentEventInvocation input{
            std::make_shared<m1tmc::ExperimentEventState>(),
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
            view.phase == m1tmc::ExperimentPhase::Completed &&
            view.session_values->at("state:state").at("value") == "configuration" &&
            view.session_values->at("state:first").at("value") == 9 &&
            sends == 0,
            "Non-Play event handlers must execute real native metadata/raw access without forwarding operations."
        );

        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        session.state = m1tmc::ProtocolState::Play;
        ++session.protocol_generation;
        context.restart();
        context.run();

        require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(), "A state transition must prevent stale Configuration state commits.");

        session.state = m1tmc::ProtocolState::Configuration;
        session.protocol_generation = 3;
        const auto accepted = runner.snapshot().run_id;
        runner.run(7, 772, "protocol 772\nsend c2s 52 0000\n", &input);

        require(runner.snapshot().run_id == accepted && sends == 0, "The non-Play exception must never permit transmission scripts.");

        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        input.packet.original.context.state = m1tmc::ProtocolState::Login;
        runner.run(7, 772, source, &input);

        require(runner.snapshot().run_id == accepted, "A wrong-state packet must never enter a Configuration handler.");

        session.state = m1tmc::ProtocolState::Login;
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        context.restart();
        context.run();

        require(
            runner.snapshot().run_id == accepted + 1 &&
            runner.snapshot().phase == m1tmc::ExperimentPhase::Completed &&
            runner.snapshot().session_values->at("state:state").at("value") == "login",
            "Unknown Login layouts must now support observation-only native metadata and raw access."
        );

        session.state = m1tmc::ProtocolState::Configuration;
        input.packet.original.context.state = session.state;
        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        runner.closed_observer()(7);
        context.restart();
        context.run();

        require(runner.snapshot().phase == m1tmc::ExperimentPhase::Failed && !input.state->available(), "Disconnect must cancel Configuration work and invalidate retained state.");

        input.state = std::make_shared<m1tmc::ExperimentEventState>();
        runner.run(7, 772, source, &input);
        runner.stop();
        context.restart();
        context.run();

        require(
            runner.snapshot().phase == m1tmc::ExperimentPhase::Stopped &&
            !input.state->available() &&
            sends == 0,
            "Stop must cancel Configuration invocations without forwarding traffic or committing state."
        );
    }
}

}
