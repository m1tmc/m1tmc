#include "control/ExperimentRunner.hpp"

#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace {

using m1tmc::ExperimentRunner;
using m1tmc::parse_experiment_script;
using std::string;
using std::string_view;

void require(bool condition, string_view message) {
    if (!condition) throw std::runtime_error(string(message));
}

struct Fixture {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("m1tmc-experiment-" + std::to_string(getpid()) + ".m1t");
    ~Fixture() { std::error_code error; std::filesystem::remove(path, error); }
    void write(string_view content) { std::ofstream output(path); output << content; }
};

void test_parser() {
    const auto parsed = parse_experiment_script("\n send c2s 0x34 0005\r\nwait 25\nsend s2c 0x0a 0300\n");
    require(parsed && parsed->sends == 2 && parsed->duration_ms == 225 && parsed->steps[0].line == 2, "Scripts must preserve line numbers and account for send spacing.");
    for (const auto& invalid : {"", "wait 1", "wait 0\nsend c2s 1 -", "wait 10001\nsend c2s 1 -", "send c2s 0x34 0009", "sessions", "send c2s 0x34 0000\nexec echo test", "send 2 c2s 0x34 0000", "send c2s 1 -\nwait 1 extra"}) require(!parse_experiment_script(invalid), "Invalid scripts must fail before execution.");
    string sends;
    for (int index = 0; index < 65; ++index) sends += "send c2s 0xc -\n";
    require(!parse_experiment_script(sends), "Send count must be bounded.");
    string steps = "send c2s 0xc -\n";
    for (int index = 0; index < 256; ++index) steps += "wait 1\n";
    require(!parse_experiment_script(steps), "Step count must be bounded.");
    require(!parse_experiment_script("send c2s 0xc -\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000\nwait 10000"), "Total scheduled duration must include send spacing.");
    require(!parse_experiment_script(string(65537, ' ')), "Script bytes must be bounded.");
    require(!parse_experiment_script("send c2s 1 " + string(8192, '0')), "Line length must be bounded.");
}


void test_templates() {
    const auto script = parse_experiment_script("packet slot c2s 0x34 0000\nset slot slotId=5\nsend slot\nwait 1\nset slot slotId=0\nsend slot\n");
    require(script && script->steps.size() == 3 && script->sends == 2, "Template declarations and edits must compile into send/wait steps only.");
    require(script->steps[0].packet.payload[1] == std::byte{5} && script->steps[2].packet.payload[1] == std::byte{0}, "Each send must retain its own template snapshot.");
    require(script->steps[0].line == 3 && script->steps[2].line == 6, "Compiled sends must retain source line numbers.");
    const auto text = parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"hello = world\"\nsend title");
    require(text && text->steps[0].packet.payload[0] == std::byte{13} && text->steps[0].packet.payload.size() == 14, "String expressions must retain spaces and equals signs and rebuild lengths.");
    const auto nbt = parse_experiment_script("packet message s2c 0x1c 08000161\nset message reason.value=\"\\u0000\"\nsend message");
    require(nbt && nbt->steps[0].packet.payload == std::vector<std::byte>{std::byte{8}, std::byte{0}, std::byte{2}, std::byte{0xc0}, std::byte{0x80}}, "Templates must reuse validated NBT field encoders.");
    for (const auto& invalid : {"send missing", "set missing slotId=5", "packet slot c2s 0x34 0000\npacket slot c2s 0x34 0001\nsend slot", "packet 1bad c2s 0x34 0000\nsend 1bad", "packet c2s c2s 0x34 0000\nsend c2s", "packet slot c2s 0x34 0000\nset slot slotId=9\nsend slot", "packet slot c2s 0x34 0000\nsend slot\nset slot absent=1", "packet opaque c2s 0x7fff 00\nset opaque x=2\nsend opaque", "packet slot c2s 0x34 0000"}) require(!parse_experiment_script(invalid), "Invalid template operations must reject the entire script.");
    require(!parse_experiment_script("packet title c2s 0x2f 0161\nset title name=\"" + string(5000, 'x') + "\"\nsend title"), "Edits must preserve the 4 KiB script packet limit.");
    string many;
    for (int index = 0; index < 33; ++index) many += "packet p" + std::to_string(index) + " c2s 0xc -\n";
    many += "send p0";
    require(!parse_experiment_script(many), "Template count must be bounded.");
    string large, unicode;
    for (int index = 0; index < 600; ++index) unicode += "\xf0\x9f\x98\x80";
    for (int index = 0; index < 19; ++index) large += "packet p" + std::to_string(index) + " s2c 0x1c 080000\nset p" + std::to_string(index) + " reason.value=\"" + unicode + "\"\n";
    large += "send p0";
    const auto oversized = parse_experiment_script(large);
    require(large.size() < 65536 && !oversized && oversized.error().contains("Template payloads"), "Aggregate template bytes must be bounded even when NBT encoding expands Unicode.");
}

void test_await_parser() {
    const auto script = parse_experiment_script("await c2s 0x34 100 slotId=5\nsend c2s 0x34 0000");
    require(script && script->duration_ms == 200 && script->steps[0].await_ms == 100 && script->steps[0].condition == "slotId=5", "Await must preserve filters and budget its maximum timeout.");
    require(parse_experiment_script("await s2c 0x7fff 1\nsend c2s 0xc -").has_value(), "Opaque packet IDs must support unconditional waits.");
    for (const auto& invalid : {"await c2s 52 0", "await c2s 52 10001", "await c2s 52", "await bad 52 1", "await c2s bad 1", "await c2s 52 1 slotId", "await c2s 52 1 slotId="}) require(!parse_experiment_script(string(invalid) + "\nsend c2s 0xc -"), "Invalid await syntax must fail.");
    require(!parse_experiment_script("await c2s 52 10000\nawait c2s 52 10000\nawait c2s 52 10000\nawait c2s 52 10000\nwait 10000\nwait 10000\nsend c2s 0xc -"), "Timeouts and waits must share the duration limit.");
}

m1tmc::PlayPacketEvent slot_event() {
    m1tmc::PlayPacketEvent event;
    event.sequence = 123;
    event.original.context = {772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer};
    event.original.identifier = 52;
    event.original.payload = {std::byte{0}, std::byte{5}};
    return event;
}

void test_await_matching() {
    Fixture fixture;
    fixture.write("await c2s 0x34 1000 slotId=5\nawait c2s 0x34 1000\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return ++sends; }, [](string) {});
    auto observe = runner.observer();
    runner.command("script-run 7 " + fixture.path.string());
    observe(7, slot_event());
    context.poll();
    require(runner.command("script-status")->contains("waiting at line 1"), "Packets before arming must not be retained as matches.");
    observe(8, slot_event());
    for (int type = 0; type < 10; ++type) {
        auto event = slot_event();
        if (type == 0) event.injected = true;
        if (type == 1) event.original.identifier = 1;
        if (type == 2) event.original.context.protocol_version = 771;
        if (type == 3) event.original.context.state = m1tmc::ProtocolState::Login;
        if (type == 4) event.original.context.direction = m1tmc::PacketDirection::ServerToClient;
        if (type == 5) event.original.payload[1] = std::byte{4};
        if (type == 6) event.original.payload.clear();
        if (type == 7) event.delivery = m1tmc::PlayPacketDelivery{123, true, ""};
        if (type == 8) event.decode_error = m1tmc::PlayPacketDecodeError::InvalidPacketData;
        if (type == 9) event.interception = m1tmc::PlayPacketInterception{123, "held", 1, 5};
        observe(7, event);
    }
    require(runner.command("script-status")->contains("waiting at line 1"), "Unrelated, injected and malformed events must not match.");
    observe(7, slot_event());
    observe(7, slot_event());
    require(sends == 0, "Matching must never send synchronously.");
    context.poll();
    require(runner.command("script-status")->contains("waiting at line 2"), "One event must consume only one armed wait.");
    observe(7, slot_event());
    require(sends == 0, "Second match must also defer sending.");
    context.run();
    require(sends == 1 && runner.command("script-status")->contains("completed"), "Matches must resume once without stale timeout interference.");
}

void test_await_timeout_and_stop() {
    Fixture fixture;
    fixture.write("await c2s 0x34 1 slotId=5\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return ++sends; }, [](string) {});
    runner.command("script-run 7 " + fixture.path.string());
    context.run();
    runner.observer()(7, slot_event());
    require(sends == 0 && runner.command("script-status")->contains("timed out"), "Timeout must stop later steps and ignore late matches.");
    fixture.write("await c2s 0x34 1000\nsend c2s 0x34 0000");
    context.restart();
    runner.command("script-run 7 " + fixture.path.string());
    context.poll();
    runner.command("script-stop");
    runner.observer()(7, slot_event());
    runner.command("script-run 7 " + fixture.path.string());
    context.poll();
    require(runner.command("script-status")->contains("waiting"), "Restart must ignore old cancellation callbacks.");
    runner.observer()(7, slot_event());
    context.run();
    require(sends == 1, "Only the restarted run may send.");
    context.restart();
    std::function<void(std::uint64_t, const m1tmc::PlayPacketEvent&)> observer;
    {
        ExperimentRunner temporary(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return ++sends; }, [](string) {});
        observer = temporary.observer();
        temporary.command("script-run 7 " + fixture.path.string());
        context.poll();
    }
    observer(7, slot_event());
    context.run();
    require(sends == 1, "Observers must be safe after runner destruction.");
}

void test_runner() {
    Fixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 1\nsend c2s 0x34 0000\n");
    boost::asio::io_context context;
    std::size_t sends = 0;
    std::vector<string> output;
    ExperimentRunner runner(context, [&](auto session, const auto& packet, auto direction) -> std::expected<std::uint64_t, string> {
        require(session == 7 && direction == m1tmc::PacketDirection::ClientToServer && packet.identifier == 52, "Every step must target the explicitly bound session and direction.");
        ++sends;
        return 100 + sends;
    }, [&](string line) { output.push_back(std::move(line)); });
    require(runner.command("script-check " + fixture.path.string())->contains("Nothing sent") && sends == 0, "Validation must have no network effects.");
    require(runner.command("script-run 7 " + fixture.path.string())->contains("started"), "Valid run must start.");
    require(runner.command("script-run 8 " + fixture.path.string())->contains("already running"), "Concurrent runs must be rejected.");
    context.run();
    require(sends == 2 && runner.command("script-status")->contains("completed"), "Successful sequence must complete in order.");
    require(output.size() == 3 && output[0].contains("101") && output[1].contains("102") && output[2].contains("acceptance is not confirmed"), "Logs must identify sends without claiming Minecraft acceptance.");
    require(!runner.command("sessions"), "Ordinary console commands must remain available.");
    fixture.write("send c2s 0x34 0005\nbad-command");
    require(runner.command("script-run 7 " + fixture.path.string())->contains("Line 2"), "The entire file must validate before a run starts.");
    require(sends == 2, "A later syntax error must not allow earlier sends.");
}

void test_stop_restart_and_rejection() {
    Fixture fixture;
    fixture.write("send c2s 0x34 0005\nwait 500\nsend c2s 0x34 0000");
    boost::asio::io_context context;
    std::size_t sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { ++sends; return sends; }, [](string) {});
    runner.command("script-run 2 " + fixture.path.string());
    context.run_for(std::chrono::milliseconds(5));
    require(sends == 1, "First send must execute before the delayed steps.");
    require(runner.command("script-stop")->contains("not undone"), "Stop must explain queued sends remain queued.");
    context.restart(); context.run();
    require(sends == 1, "Cancellation must suppress pending callbacks.");
    runner.command("script-run 2 " + fixture.path.string());
    runner.command("script-stop");
    fixture.write("send c2s 0x34 0000");
    runner.command("script-run 2 " + fixture.path.string());
    context.restart(); context.run();
    require(sends == 2, "A cancelled generation must not execute after restart.");
    fixture.write("send c2s 0x34 0005\nsend c2s 0x34 0000");
    context.restart();
    std::size_t attempts = 0;
    ExperimentRunner failing(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { ++attempts; return std::unexpected("Session closed"); }, [](string) {});
    failing.command("script-run 2 " + fixture.path.string());
    context.run();
    require(attempts == 1 && failing.command("script-status")->contains("failed at line 1"), "Rejected sends must stop all later steps.");
    context.restart();
    {
        ExperimentRunner destroyed(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { ++attempts; return 1; }, [](string) {});
        destroyed.command("script-run 2 " + fixture.path.string());
    }
    context.run();
    require(attempts == 1, "Destroyed runners must not retain live command callbacks.");
}

}

int main() {
    test_parser();
    test_await_parser();
    test_await_matching();
    test_await_timeout_and_stop();
    test_templates();
    test_runner();
    test_stop_restart_and_rejection();
}
