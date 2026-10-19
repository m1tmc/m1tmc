#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"

#include <algorithm>
#include <cstdio>

using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::ExperimentStepState;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::test::require;

namespace {

void test_repeated_branches() {
    const std::string source = "protocol 772\nlet counter = 0\nrepeat 3\nif counter < 2\nsend c2s 52 0000\nelse\nsend c2s 52 0001\nendif\nlet counter = counter + 1\nendrepeat\n";
    boost::asio::io_context context;
    std::uint64_t sends = 0;
    ExperimentRunner runner(context, [&](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> {
        return ++sends;
    }, {});
    require(runner.run(1, 772, source).starts_with("Script started"), "Branch script must start.");
    const auto initial = runner.snapshot();
    require(!initial.source_step && std::all_of(initial.step_states.begin(), initial.step_states.end(), [](auto state) { return state == ExperimentStepState::Pending; }), "New runs must start without execution evidence.");
    context.run();
    const auto done = runner.snapshot();
    const auto script = m1tmc::parse_experiment_script(source);
    require(done.phase == ExperimentPhase::Completed && sends == 3 && script, "Only the chosen branch may send on each iteration.");
    unsigned true_entered = 0;
    unsigned true_skipped = 0;
    unsigned false_entered = 0;
    unsigned false_skipped = 0;
    for (std::size_t index = 0; index < script->steps.size(); ++index) {
        require(done.step_states[index] != ExperimentStepState::Pending, "Every completed occurrence must be entered or skipped.");
        if (script->steps[index].line == 5) {
            true_entered += done.step_states[index] == ExperimentStepState::Entered;
            true_skipped += done.step_states[index] == ExperimentStepState::Skipped;
        } else if (script->steps[index].line == 7) {
            false_entered += done.step_states[index] == ExperimentStepState::Entered;
            false_skipped += done.step_states[index] == ExperimentStepState::Skipped;
        }
    }
    require(true_entered == 2 && true_skipped == 1 && false_entered == 1 && false_skipped == 2, "Evidence must retain each repeated branch decision.");
    require(done.source_step && script->steps[done.source_step - 1].line == done.source_line, "Source occurrence must identify the last entered step.");
    context.restart();
    runner.run(1, 772, source);
    const auto restarted = runner.snapshot();
    require(!done.active_source_line && !done.failure_source_line && !restarted.failure_source_line, "Completion and restart must leave no active or stale failure attribution.");
    require(restarted.run_id != done.run_id && !restarted.source_step && restarted.step_states == initial.step_states, "Restarting must reset all evidence.");
    runner.stop();
}

void test_branch_stop(bool chosen) {
    boost::asio::io_context context;
    ExperimentRunner runner(context, [](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> { return 1; }, {});
    const std::string source = chosen
        ? "protocol 772\nif 1 == 1\nwait 10000\nelse\nsend c2s 52 0000\nendif\nsend c2s 52 0001\n"
        : "protocol 772\nif 0 == 1\nsend c2s 52 0000\nelse\nwait 10000\nendif\nsend c2s 52 0001\n";
    require(runner.run(1, 772, source).starts_with("Script started"), "Stop fixture must start.");
    context.poll_one();
    const auto decision = runner.snapshot();
    require(decision.source_step == 1 && decision.source_line == 2 && decision.step_states[0] == ExperimentStepState::Entered, "Branch jumps must preserve the actual source occurrence.");
    require(!decision.active_source_line && !decision.failure_source_line, "A resolved condition must not look like an active operation or a failure.");
    require(decision.step_states[chosen ? 3 : 1] == ExperimentStepState::Skipped, "The unchosen arm must be skipped as soon as its condition resolves.");
    require(decision.step_states.back() == ExperimentStepState::Pending, "Future steps remain pending.");
    context.poll_one();
    require(runner.snapshot().active_source_line == (chosen ? 3 : 5), "An actual asynchronous delay must identify its live source line.");
    runner.stop();
    require(!runner.snapshot().active_source_line && !runner.snapshot().failure_source_line, "Stop must clear activity without attributing a node failure.");
    const auto stopped = runner.snapshot();
    require(stopped.phase == ExperimentPhase::Stopped && stopped.step_states.back() == ExperimentStepState::Pending, "Stop must preserve unresolved future steps.");
}

void test_failed_condition() {
    boost::asio::io_context context;
    ExperimentRunner runner(context, [](std::uint64_t, const MinecraftPacket&, PacketDirection) -> std::expected<std::uint64_t, std::string> { return 1; }, {});
    runner.run(1, 772, "protocol 772\nif 1 / 0 == 1\nsend c2s 52 0000\nelse\nsend c2s 52 0001\nendif\n");
    context.run();
    const auto failed = runner.snapshot();
    require(failed.phase == ExperimentPhase::Failed && failed.source_step == 1, "Runtime comparison failures must identify the If occurrence.");
    require(failed.failure_source_line == 2 && !failed.active_source_line, "Evaluation errors must carry structured failure attribution without active feedback.");
    require(failed.step_states.front() == ExperimentStepState::Entered && std::all_of(failed.step_states.begin() + 1, failed.step_states.end(), [](auto state) { return state == ExperimentStepState::Pending; }), "An unresolved condition must not claim either arm was skipped or entered.");
}

}

int main() {
    try {
        test_repeated_branches();
        test_branch_stop(false);
        test_branch_stop(true);
        test_failed_condition();
        std::puts("PASS: entered and skipped branch evidence, repeated occurrences, stop and reset");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
