// SPDX-License-Identifier: MPL-2.0

#include "ExperimentTestSupport.hpp"
#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"

#include <cstdio>
#include <new>
#include <stdexcept>

namespace {

using m1tmc::ExecutionPermission;
using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::test::require;
using std::expected;
using std::string;
using std::uint64_t;

void check_send_exceptions_revoke_before_later_steps() {
    for (const bool allocation_failure : {false, true}) {
        boost::asio::io_context context;
        auto permission = std::make_shared<std::atomic<bool>>(true);
        unsigned attempts = 0;
        ExperimentRunner runner(context,
            [&](auto, const auto&, auto) -> expected<uint64_t, string> {
                ++attempts;

                if (allocation_failure) {
                    throw std::bad_alloc();
                }

                throw std::runtime_error("send fixture failure");
            },
            {}, {}, {}, m1tmc::test::experiments::play_session);

        require(runner.run(7, 772, "send c2s 52 0001\nsend c2s 52 0002", nullptr, permission).contains("started"), "The dispatch fixture must start normally.");

        context.run();
        const auto result = runner.snapshot();

        require(result.phase == ExperimentPhase::Failed, "A throwing sender must fail the run without escaping the I/O context.");
        require(!permission->load(), "A throwing sender must revoke authorization synchronously.");
        require(attempts == 1, "A host failure must suppress every later send.");
        require(result.queued == 0 && result.written == 0, "A throwing sender provides no evidence that its packet was queued or written.");
        require(result.failure_source_line == 1, "The host failure must retain the originating source line.");
        require(result.message.contains("host execution failure"), "The retained result must identify a host dispatch failure.");
    }
}

void check_throwing_output_cannot_hide_failure_or_retain_permission() {
    boost::asio::io_context context;
    auto permission = std::make_shared<std::atomic<bool>>(true);
    ExperimentRunner runner(context, {}, [](string) {
        throw std::runtime_error("output fixture failure");
    });

    require(runner.run(0, 772, "show 1\nlet second = 2\nshow second", nullptr, permission).contains("started"), "The output fixture must start a local calculation.");

    context.run();
    const auto result = runner.snapshot();

    require(result.phase == ExperimentPhase::Failed && !permission->load(), "A broken output callback must fail closed even if reporting also throws.");
    require(result.step == 1, "A broken output callback must not execute later calculation steps.");
    require(result.message.contains("output fixture failure"), "The snapshot must retain the failure when its output callback cannot display it.");
}

void check_old_exception_cannot_fail_a_replacement_run() {
    boost::asio::io_context context;
    ExperimentRunner* current = nullptr;
    auto first_permission = std::make_shared<std::atomic<bool>>(true);
    auto next_permission = std::make_shared<std::atomic<bool>>(true);
    std::vector<uint64_t> sessions;
    ExperimentRunner runner(context,
        [&](uint64_t session, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
            sessions.push_back(session);

            if (session == 1) {
                current->stop();

                require(current->run(2, 772, "send c2s 52 0002", nullptr, next_permission).contains("started"), "The callback must explicitly accept a replacement run.");

                throw std::runtime_error("retired sender failure");
            }

            return 42;
        },
        {}, {}, {}, m1tmc::test::experiments::play_session);
    current = &runner;
    runner.run(1, 772, "send c2s 52 0001\nsend c2s 52 0003", nullptr, first_permission);
    context.run();

    require(sessions == std::vector<uint64_t>{1, 2}, "A retired callback must not execute its remaining source or suppress its replacement.");
    require(!first_permission->load() && next_permission->load(), "A retired exception must revoke only its originating execution permission.");
    require(runner.snapshot().phase == ExperimentPhase::Completed && runner.snapshot().queued == 1, "The replacement run must complete with its own accounting.");
}

void check_replacement_armer_exceptions_cancel_and_ignore_late_results() {
    boost::asio::io_context context;
    auto permission = std::make_shared<std::atomic<bool>>(true);
    m1tmc::ReplacementCompletion late;
    unsigned cancellations = 0;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, [&](auto, const auto&, auto, auto, m1tmc::ReplacementCompletion completion, ExecutionPermission allowed) -> expected<void, string> {
            require(allowed == permission, "The replacement armer must receive the originating execution permission.");

            late = std::move(completion);
            throw std::runtime_error("replacement fixture failure");
        },
        [&](auto) {
            require(!permission->load(), "Replacement cancellation must observe already revoked authorization.");

            ++cancellations;
        }, m1tmc::test::experiments::play_session);
    runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 1000\nsend slot", nullptr, permission);
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Failed && cancellations == 1, "A throwing armer must cancel its accepted replacement scope once.");
    require(static_cast<bool>(late), "The fixture must retain a real callback from the failed arming attempt.");

    late(99);

    require(sends == 0 && runner.snapshot().replaced == 0, "A late replacement completion must not revive failed execution or fabricate a decision.");
}

void check_replacement_timeout_contains_cancellation_errors() {
    boost::asio::io_context context;
    auto permission = std::make_shared<std::atomic<bool>>(true);
    unsigned cancellations = 0;
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        {}, [](auto, const auto&, auto, auto, auto, auto) -> expected<void, string> {
            return {};
        },
        [&](auto) {
            ++cancellations;
            throw std::runtime_error("cancellation fixture failure");
        }, m1tmc::test::experiments::play_session);

    require(runner.run(7, 772, "packet slot c2s 52 0000\nreplace-next slot 100\nsend slot", nullptr, permission).contains("started"), "The timeout fixture must accept a bounded replacement request.");

    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Failed && !permission->load(), "A throwing cancellation callback on the timer path must fail closed without escaping the I/O context.");
    require(cancellations == 1 && sends == 0, "The failed timeout must neither retry cancellation recursively nor execute later sends.");
    require(runner.snapshot().message.contains("cancellation fixture failure"), "Timer callback failures must retain the host diagnostic.");
}

void check_await_timeout_contains_reporting_errors() {
    boost::asio::io_context context;
    auto permission = std::make_shared<std::atomic<bool>>(true);
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](const string& line) {
            if (line.contains("timed out")) {
                throw std::runtime_error("timeout reporting fixture failure");
            }
        }, {}, {}, m1tmc::test::experiments::play_session);

    require(runner.run(7, 772, "await c2s 52 1\nsend c2s 52 0001", nullptr, permission).contains("started"), "The reporting fixture must first reach an ordinary Await timeout.");

    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Failed && !permission->load(), "A throwing timeout reporter must be contained at the same dispatch boundary as scheduled operations.");
    require(sends == 0 && runner.snapshot().failure_source_line == 1, "A failed timeout report must preserve the source line and suppress later packets.");
}

void check_observation_reporting_errors_revoke_pending_execution() {
    boost::asio::io_context context;
    auto permission = std::make_shared<std::atomic<bool>>(true);
    unsigned sends = 0;
    ExperimentRunner runner(
        context, [&](auto, const auto&, auto) -> expected<uint64_t, string> {
            return ++sends;
        },
        [](const string& line) {
            if (line.contains("matched original packet")) {
                throw std::runtime_error("observation reporting fixture failure");
            }
        }, {}, {}, m1tmc::test::experiments::play_session);

    require(runner.run(7, 772, "await c2s 52 1000\nsend c2s 52 0001", nullptr, permission).contains("started"), "The observation fixture must accept a script waiting for a later packet.");
    require(context.run_one_for(std::chrono::seconds(1)) == 1, "Scheduled Await dispatch must complete within the test deadline.");
    require(runner.snapshot().phase == ExperimentPhase::AwaitingPacket, "The real scheduled dispatch must enter Await before delivering its observation.");

    auto packet = m1tmc::test::experiments::slot_event();
    packet.original.context = {772, m1tmc::ProtocolState::Play, PacketDirection::ClientToServer};
    packet.original.identifier = 52;
    packet.original.payload = {std::byte{0}, std::byte{1}};
    packet.sequence = 1;

    runner.observer()(7, packet);
    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Failed && !permission->load(), "A throwing observer reporter must fail execution without escaping into packet observation delivery.");
    require(sends == 0 && runner.snapshot().message.contains("observation reporting fixture failure"), "Observation failure must retain its diagnostic and suppress the continuation scheduled after a successful match.");
}

}

int main() {
    try {
        check_send_exceptions_revoke_before_later_steps();
        check_throwing_output_cannot_hide_failure_or_retain_permission();
        check_old_exception_cannot_fail_a_replacement_run();
        check_replacement_armer_exceptions_cancel_and_ignore_late_results();
        check_replacement_timeout_contains_cancellation_errors();
        check_await_timeout_contains_reporting_errors();
        check_observation_reporting_errors_revoke_pending_execution();
        std::puts("PASS: dispatch failures revoke authorization and preserve execution generations");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
