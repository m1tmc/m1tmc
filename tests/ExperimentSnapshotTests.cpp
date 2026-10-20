#include "TestSupport.hpp"
#include "control/ExperimentRunner.hpp"

#include <chrono>

namespace {

using boost::asio::io_context;
using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::MinecraftPacket;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketDelivery;
using m1tmc::PlayPacketEvent;
using m1tmc::ReplacementCompletion;
using m1tmc::test::require;
using std::chrono::milliseconds;
using std::expected;
using std::string;
using std::uint64_t;

void check_delivery_and_restart() {
    io_context context;
    uint64_t sequence = 100;
    ExperimentRunner runner(context, [&](uint64_t session, const MinecraftPacket&, PacketDirection) -> expected<uint64_t, string> {
        require(session == 7, "Script sends must keep their original target session.");
        return ++sequence;
    }, [](const string&) {});

    require(!runner.snapshot().active() && runner.snapshot().phase == ExperimentPhase::Idle, "A new runner must have an idle typed snapshot.");

    runner.run(7, 772, "send c2s 0x34 0005\nwait 10000\nsend c2s 0x34 0000");
    context.run_for(milliseconds(120));
    const auto first = runner.snapshot();

    require(first.run_id == 1 && first.active() && first.queued == 1 && first.written == 0 && first.unconfirmed == 1 && first.source_line == 2,
        "A queued send must remain unconfirmed while later script steps wait.");

    PlayPacketEvent event;
    event.delivery = PlayPacketDelivery{101, true, {}};
    const auto observe = runner.observer();
    observe(8, event);

    require(runner.snapshot().written == 0, "A different session must not confirm a matching sequence number.");

    observe(7, event);
    event.delivery->written = false;
    observe(7, event);

    require(runner.snapshot().written == 1 && runner.snapshot().write_failed == 0 && runner.snapshot().unconfirmed == 0,
        "A matching terminal write result must be counted exactly once.");

    runner.stop();
    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::Stopped && runner.snapshot().queued == 1 && sequence == 101,
        "Stop must retain prior results and prevent future sends.");

    runner.run(7, 772, "send c2s 0x34 0002");
    context.restart();
    context.run();
    observe(7, event);

    require(runner.snapshot().run_id == 2 && runner.snapshot().phase == ExperimentPhase::Completed && runner.snapshot().written == 0 && runner.snapshot().unconfirmed == 1,
        "A completed new run must not inherit delivery from an older run.");

    event.delivery = PlayPacketDelivery{102, false, "write failed"};
    observe(7, event);
    const auto failed = runner.snapshot();

    require(failed.phase == ExperimentPhase::Completed && failed.write_failed == 1 && failed.unconfirmed == 0 && failed.write_error == "write failed",
        "Step completion must remain distinct from a later socket write failure.");
}

void check_wait_timeout_and_replacement_stop() {
    io_context context;
    unsigned cancelled = 0;
    ReplacementCompletion completion;
    ExperimentRunner runner(context, [](auto, const auto&, auto) -> expected<uint64_t, string> { return 1; }, [](const string&) {},
        [&](auto, const auto&, auto, auto, ReplacementCompletion callback, m1tmc::ReplacementPermission) -> expected<void, string> {
            completion = std::move(callback);
            return {};
        }, [&](auto) { ++cancelled; });
    runner.run(7, 772, "await c2s 0x34 100\nsend c2s 0x34 0000");
    context.run_for(milliseconds(5));

    require(runner.snapshot().phase == ExperimentPhase::AwaitingPacket && runner.snapshot().source_line == 1, "Packet waits must expose their active source line.");

    context.restart();
    context.run();

    require(runner.snapshot().phase == ExperimentPhase::TimedOut && runner.snapshot().queued == 0, "Await timeout must finish without running later sends.");

    runner.run(7, 772, "packet slot c2s 0x34 0000\nreplace-next slot 1000");
    context.restart();
    context.run_for(milliseconds(5));

    require(runner.snapshot().phase == ExperimentPhase::AwaitingReplacement && runner.snapshot().replaced == 0, "A pending replacement must not be counted as staged.");

    runner.stop();
    completion(999);

    require(cancelled == 1 && runner.snapshot().phase == ExperimentPhase::Stopped && runner.snapshot().replaced == 0,
        "Stop must cancel a pending replacement and ignore its late completion.");
}

}

int main() {
    check_delivery_and_restart();
    check_wait_timeout_and_replacement_stop();
}
