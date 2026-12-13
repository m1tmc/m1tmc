// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "platform/Files.hpp"

#include <cstdio>

namespace {

using namespace m1tmc;
using namespace std::chrono_literals;
using m1tmc::test::require;
using nlohmann::json;

struct Monitor {
    PlayPacketEventSource packets;
    SessionSnapshot session;
    ExperimentRunner runner;

    Monitor(boost::asio::io_context& context, std::uint64_t number)
        : session{number, ProtocolState::Play, 772, true, true},
          runner(context, {}, {}, {}, {}, [this](auto) { return session; }) {
        session.identity = packets.identity();
        session.protocol_generation = 3;
    }

    void start(std::string_view program, ExecutionPermission permission = {}) {
        const auto result = runner.run(session.number, 772, program, nullptr, std::move(permission));
        require(runner.snapshot().active(), result);
    }

    PlayPacketEvent slot(unsigned value) {
        auto event = packets.make_received_event({52, {std::byte{0}, static_cast<std::byte>(value)}}, {772, ProtocolState::Play, PacketDirection::ClientToServer});
        event.protocol_generation = session.protocol_generation;
        return event;
    }

    void publish(const PlayPacketEvent& event) {
        runner.observer()(session.number, event);
    }

    json shown() const {
        const auto values = runner.snapshot().shown_values;
        require(values && !values->empty(), runner.status());
        return values->rbegin()->second->value;
    }
};

void monitor_sessions() {
    const auto source = read_bounded_file(M1TMC_SESSION_MONITOR, MAXIMUM_SCRIPT_BYTES);
    require(source.has_value(), "The native session monitor must be available.");

    boost::asio::io_context context;
    Monitor first(context, 1);
    Monitor second(context, 2);
    first.start(*source);
    second.start(*source);
    const auto trigger = first.slot(1);
    first.publish(trigger);
    second.publish(second.slot(4));
    context.poll();

    require(first.runner.phase() == ExperimentPhase::AwaitingPacket, first.runner.status());
    require(second.runner.phase() == ExperimentPhase::AwaitingPacket, second.runner.status());

    first.publish(second.slot(5));
    first.publish(trigger);
    first.publish(first.slot(1));
    auto injected = first.slot(7);
    injected.injected = true;
    first.publish(injected);
    require(first.runner.phase() == ExperimentPhase::AwaitingPacket, "Foreign, repeated and injected slots must not satisfy the predicate.");

    first.publish(first.slot(3));
    context.poll();
    const auto match = first.shown();
    require(
        match.at("session") == first.session.identity &&
        match.at("previous") == 1 &&
        match.at("current") == 3 &&
        match.at("count") == 3,
        "Only eligible candidates in this session count toward a change."
    );

    first.publish(first.slot(8));
    context.poll();
    auto gap = first.slot(6);
    gap.dropped_events_before = 2;
    first.publish(gap);
    context.poll();

    const auto lost = first.shown();
    require(lost.at("status") == "lost" && lost.at("lost") == 2 && lost.at("count") == 4, "A gap must not manufacture a match.");
    require(first.runner.snapshot().lost_observations == 2 && first.runner.snapshot().handlers.front().skipped == 2, first.runner.status());

    ++first.session.protocol_generation;
    context.run_for(5300ms);
    require(first.runner.phase() == ExperimentPhase::Failed, "A new generation must end the old monitor.");

    const auto timeout = second.shown();
    require(
        timeout.at("session") == second.session.identity &&
        timeout.at("status") == "timeout" &&
        timeout.at("count") == 1 &&
        second.runner.snapshot().lost_observations == 0,
        "A silent session must time out on its own deadline and retain isolated state."
    );

    second.publish(second.slot(6));
    context.poll();
    require(second.runner.phase() == ExperimentPhase::AwaitingPacket, "A recoverable timeout must leave the monitor listening.");
    second.runner.closed_observer()(2);
    require(second.runner.phase() == ExperimentPhase::Failed, "A closed session must not resume the program.");
}

void check_waits() {
    boost::asio::io_context context;
    Monitor monitor(context, 7);
    monitor.start("await-packet p c2s 52 1000 when abs(candidate.fields.slotId - 2) > 1\nshow p.fields.slotId");
    context.poll();
    monitor.publish(monitor.slot(2));
    monitor.publish(monitor.slot(5));
    context.run();
    require(monitor.shown() == 5, "Named waits retain the original packet shape.");

    context.restart();
    monitor.start("await c2s 52 1 when true\nshow 1");
    context.run();
    require(monitor.runner.phase() == ExperimentPhase::TimedOut && !monitor.runner.snapshot().shown_values, "Legacy waits terminate on timeout.");

    context.restart();
    monitor.start("function read() -> string\nawait-result result c2s 52 1\nreturn result.status\nend\nshow read()");
    context.run();
    require(monitor.shown() == "timeout", "The caller resumes once after a timeout in a function.");

    context.restart();
    monitor.start("await c2s 52 1000\nshow 1");
    context.poll();
    auto gap = monitor.slot(3);
    gap.dropped_events_before = 1;
    monitor.publish(gap);
    context.run();
    require(monitor.runner.phase() == ExperimentPhase::Failed && !monitor.runner.snapshot().shown_values, "An ordinary wait cannot match across a reported gap.");

    const auto wait = "await-result result c2s 52 50\nshow result.status";
    context.restart();
    auto permission = std::make_shared<std::atomic<bool>>(true);
    monitor.start(wait, permission);
    context.poll();
    permission->store(false);
    context.run();
    require(monitor.runner.phase() == ExperimentPhase::Stopped && !monitor.runner.snapshot().shown_values, "Revocation wins over timeout recovery.");

    context.restart();
    monitor.start(wait);
    context.poll();
    ++monitor.session.protocol_generation;
    context.run();
    require(monitor.runner.phase() == ExperimentPhase::Failed && !monitor.runner.snapshot().shown_values, "Invalid sessions cannot recover and run later statements.");

    require(!parse_experiment_script("await-result r c2s 52 10 when 5\nshow r"), "Predicates must be boolean.");
    require(!parse_experiment_script("function effect() -> boolean\nwait 1\nreturn true\nend\nawait-result r c2s 52 10 when effect()"), "Packet predicates cannot suspend.");
    require(!parse_experiment_script("await-result r c2s 52 10\ncapture n slotId\nshow n"), "Recovery cannot imply a guaranteed match.");
    require(!parse_experiment_script("await-result r c2s 52 10 when true\nshow candidate"), "The candidate must remain local to the predicate.");
}

void native_composition() {
    boost::asio::io_context context;
    ExperimentRunner runner(context, {}, {});
    const auto result = runner.run(0, 772, R"m1t(function analyze(entries: list, raw: bytes) -> object
    let selected = []
    for each n: number in entries
        if n > 0
            selected = append(selected, n * 2)
        end
    end
    wait 1
    let ordered = sort(selected)
    return {label: join(split("slot:value", ":"), "-"), samples: ordered, total: sum(ordered), raw: slice(raw, 1, 2)}
end
show analyze([3, -1, 2, 3], bytes("ff00fe"))
)m1t");
    require(runner.snapshot().active(), result);
    context.run();

    const auto values = runner.snapshot().shown_values;
    const json expected{{"label", "slot-value"}, {"samples", {4, 6, 6}}, {"total", 16}, {"raw", {0, 254}}};
    require(values && values->begin()->second->value == expected, runner.status());
}

}

int main() {
    try {
        native_composition();
        check_waits();
        monitor_sessions();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
