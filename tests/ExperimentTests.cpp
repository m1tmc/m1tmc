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
    test_runner();
    test_stop_restart_and_rejection();
}
