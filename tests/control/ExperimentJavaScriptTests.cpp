// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"

#include <cstdio>

namespace {

using m1tmc::ExecutionPermission;
using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::SessionSnapshot;
using m1tmc::test::require;
using std::string;
using std::uint64_t;
using std::chrono::milliseconds;

string javascript_command(const string& name, const string& function) {
    const nlohmann::json definition{{"function", function}, {"inputs", {{"n", "2"}}}, {"output", "value"}};

    return "javascript " + name + " " + definition.dump() + "\n";
}

struct JavaScriptFixture {
    boost::asio::io_context context;
    SessionSnapshot binding{7, ProtocolState::Play, 772, true, true};
    ExecutionPermission permission = std::make_shared<std::atomic<bool>>(true);
    std::vector<MinecraftPacket> sent;
    ExperimentRunner runner;

    JavaScriptFixture()
        : runner(
              context,
              [this](auto session, const auto& packet, auto direction) -> std::expected<uint64_t, string> {
                  require(session == binding.number && direction == PacketDirection::ClientToServer, "JavaScript continuation must retain its selected session and packet direction.");

                  sent.push_back(packet);

                  return sent.size();
              },
              {}, {}, {},
              [this](auto number) -> std::optional<SessionSnapshot> {
                  if (number != binding.number) {
                      return {};
                  }

                  return binding;
              }) {
        binding.identity = "javascript-origin";
        binding.protocol_generation = 3;
    }

    template <class Predicate>
    void wait_for(Predicate ready, const string& failure) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        context.restart();

        while (!ready() && std::chrono::steady_clock::now() < deadline) {
            context.run_one_for(milliseconds(10));
        }

        require(ready(), failure);
    }

    void start(const string& source) {
        const auto result = runner.run(binding.number, *binding.protocol, source, nullptr, permission);

        require(result.contains("started"), "The JavaScript execution fixture must start: " + result);
    }

    void wait_for_pending_call() {
        wait_for([&] {
            return runner.snapshot().message.contains("waiting for JavaScript");
        },
            "The runner must reach an actual pending QuickJS invocation before testing its lifecycle.");
    }

    void finish() {
        wait_for([&] {
            return !runner.snapshot().active();
        },
            "The runner must reach a terminal state within the bounded host deadline.");
    }
};

void check_sequential_calls_preserve_numeric_results_and_packet_order() {
    JavaScriptFixture fixture;
    const auto second = nlohmann::json{{"function", "input => ({value: input.previous * 2})"}, {"inputs", {{"previous", "first"}}}, {"output", "value"}};
    fixture.start(javascript_command("first", "async input => ({value: input.n + 1})") + "javascript second " + second.dump() +
                  "\npacket slot c2s 52 0000\nset-value slot slotId second\nsend slot");

    fixture.finish();

    require(fixture.runner.snapshot().phase == ExperimentPhase::Completed, "Consecutive calls must resume after each one-shot JavaScript worker stops.");
    require(fixture.sent.size() == 1, "Only the final explicit Send may queue traffic after both numeric results are retained.");
    require(fixture.sent[0].identifier == 52 && fixture.sent[0].payload == std::vector{std::byte{0}, std::byte{6}}, "Real QuickJS outputs must flow through native variables and packet encoding without changing evaluation order.");
    require(fixture.runner.snapshot().queued == 1 && fixture.runner.snapshot().written == 0, "Completing the script must not turn a queued packet into a confirmed socket write.");
}

void check_invalid_results_and_rejections_suppress_later_sends() {
    const std::vector<std::pair<string, string>> cases{
        {"() => ({value: 'wrong type'})", "declared numeric output"},
        {"() => ({value: 1, extra: 2})", "declared numeric output"},
        {"async () => { throw Error('rejected fixture'); }", "rejected fixture"},
        {"() => ({value: Infinity})", "Invalid JavaScript output"}
    };

    for (const auto& [implementation, diagnostic] : cases) {
        JavaScriptFixture fixture;
        fixture.start(javascript_command("result", implementation) + "send c2s 52 0001");

        fixture.finish();

        const auto result = fixture.runner.snapshot();

        require(result.phase == ExperimentPhase::Failed, "An invalid JavaScript result must fail its originating run: " + implementation);
        require(result.message.contains(diagnostic), "The retained failure must explain the actual JavaScript boundary error: " + result.message);
        require(result.failure_source_line == 1, "JavaScript failures must retain their source node's script line.");
        require(!fixture.permission->load() && fixture.sent.empty(), "A failed JavaScript call must revoke permission before any later network action.");
    }
}

void check_cancelled_call_cannot_resume_a_replacement_execution() {
    JavaScriptFixture fixture;
    fixture.start(javascript_command("pending", "() => new Promise(() => {})") + "send c2s 52 0001");
    fixture.wait_for_pending_call();
    const auto retired_run = fixture.runner.snapshot().run_id;
    fixture.runner.stop();

    require(!fixture.permission->load(), "Stop must revoke the pending call before returning.");

    fixture.permission = std::make_shared<std::atomic<bool>>(true);
    fixture.start("send c2s 52 0002");

    fixture.finish();
    fixture.context.restart();
    fixture.context.poll();

    require(fixture.runner.snapshot().run_id != retired_run && fixture.runner.snapshot().phase == ExperimentPhase::Completed, "A cancelled call and its timer must not fail or resume a replacement execution.");
    require(fixture.sent.size() == 1 && fixture.sent[0].payload == std::vector{std::byte{0}, std::byte{2}}, "Only the explicitly submitted replacement source may send after cancellation.");
}

void check_session_replacement_invalidates_a_pending_call() {
    JavaScriptFixture fixture;
    fixture.start(javascript_command("pending", "() => new Promise(() => {})") + "send c2s 52 0001");
    fixture.wait_for_pending_call();
    fixture.binding.identity = "replacement-with-reused-number";
    ++fixture.binding.protocol_generation;

    fixture.finish();

    require(fixture.runner.snapshot().phase == ExperimentPhase::Failed && !fixture.permission->load(), "Replacing a session while JavaScript is pending must synchronously invalidate its next dispatch.");
    require(fixture.runner.snapshot().message.contains("session or protocol generation changed") && fixture.sent.empty(), "A session mismatch must take precedence over a late JavaScript result and suppress later packets.");
}

void check_await_timeout_releases_prepared_javascript() {
    JavaScriptFixture fixture;
    const auto call = javascript_command("value", "() => ({value: 1})");
    fixture.start("await c2s 52 1\n" + call + "send c2s 52 0001");
    fixture.finish();

    const auto timed_out = fixture.runner.snapshot();

    require(
        timed_out.phase == ExperimentPhase::TimedOut &&
        timed_out.failure_source_line == 1 &&
        fixture.sent.empty(),
        "Await must time out before the prepared call or any sends execute."
    );

    fixture.permission = std::make_shared<std::atomic<bool>>(true);
    bool accepted = false;
    fixture.wait_for([&] {
        if (accepted) {
            return true;
        }

        const auto result = fixture.runner.run(fixture.binding.number, *fixture.binding.protocol, call + "send c2s 52 0002", nullptr, fixture.permission);
        accepted = result.contains("started");

        require(accepted || result.contains("Previous JavaScript worker is stopping"), "A later run must either start or wait for the timed-out run's worker cleanup.");

        return accepted;
    },
        "The timed-out run must release its prepared JavaScript worker.");
    fixture.finish();

    require(
        fixture.runner.snapshot().phase == ExperimentPhase::Completed &&
        fixture.sent.size() == 1 &&
        fixture.sent.front().payload == std::vector{std::byte{0}, std::byte{2}},
        "Only the later accepted run may send after the timeout."
    );
}

}

int main() {
    try {
        check_sequential_calls_preserve_numeric_results_and_packet_order();
        check_invalid_results_and_rejections_suppress_later_sends();
        check_cancelled_call_cannot_resume_a_replacement_execution();
        check_session_replacement_invalidates_a_pending_call();
        check_await_timeout_releases_prepared_javascript();
        std::puts("PASS: actual QuickJS calls through execution dispatch, native packet output, cancellation and session isolation");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
