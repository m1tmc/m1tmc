#include "control/ExperimentRunner.hpp"

#include <boost/asio/steady_timer.hpp>
#include <charconv>
#include <chrono>
#include <sstream>

namespace m1tmc {

using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

struct ExperimentRunner::State : std::enable_shared_from_this<State> {
    State(boost::asio::io_context& context, Send send, std::function<void(string)> output) : timer(context), send(std::move(send)), output(std::move(output)) {}

    void schedule(uint64_t milliseconds) {
        timer.expires_after(std::chrono::milliseconds(milliseconds));
        timer.async_wait([self = shared_from_this(), generation = generation](const boost::system::error_code& error) {
            if (error || !self->running || generation != self->generation) return;
            self->advance();
        });
    }

    void advance() {
        if (index == script.steps.size()) {
            running = false;
            status = "completed";
            output("Script completed: " + to_string(queued) + " sends queued. Minecraft acceptance is not confirmed.");
            return;
        }
        const auto& step = script.steps[index++];
        if (step.wait_ms) { schedule(step.wait_ms); return; }
        const auto result = send(session, step.packet, step.direction);
        if (!result) {
            running = false;
            status = "failed at line " + to_string(step.line) + ": " + result.error();
            output("Script " + status + ". Previously queued sends are not undone.");
            return;
        }
        ++queued;
        output("Script line " + to_string(step.line) + ": send " + to_string(*result) + " queued for session " + to_string(session) + ". Minecraft acceptance is not confirmed.");
        schedule(100);
    }

    void stop() {
        running = false;
        ++generation;
        timer.cancel();
        status = "stopped";
    }

    boost::asio::steady_timer timer;
    Send send;
    std::function<void(string)> output;
    ExperimentScript script;
    uint64_t session = 0;
    uint64_t generation = 0;
    std::size_t index = 0;
    std::size_t queued = 0;
    bool running = false;
    string status = "idle";
};

ExperimentRunner::ExperimentRunner(boost::asio::io_context& context, Send send, std::function<void(string)> output) : state(std::make_shared<State>(context, std::move(send), std::move(output))) {}

ExperimentRunner::~ExperimentRunner() {
    state->stop();
    state->send = {};
    state->output = {};
}

std::optional<string> ExperimentRunner::command(string_view text) {
    std::istringstream input{string(text)};
    string action;
    input >> action;
    if (!action.starts_with("script-")) return std::nullopt;
    if (action == "script-help") return "script-check <path> | script-run <session> <path> | script-status | script-stop\nFile: packet <name> <c2s|s2c> <id> <hex|-> | set <name> <path>=<value> | send <name> | send <c2s|s2c> <id> <hex|-> | wait <1..10000 ms>. One statement per line. No shell commands or loops.\nLimits: 64 KiB file, 256 statements, 32 templates/64 KiB combined, 64 sends, 4 KiB payload, 60 seconds scheduled delay. Sends have 100 ms spacing.\nTemplates and edits resolve before execution; each send snapshots its current template. One run at a time. Validation precedes execution; send rejection stops the run. Stop cannot undo queued sends.";
    if (action == "script-status" || action == "script-stop") {
        string extra;
        if (input >> extra) return "This script command takes no arguments.";
        if (action == "script-stop") {
            if (!state->running) return "No script is running.";
            state->stop();
            return "Script stopped. Previously queued sends are not undone.";
        }
        return "Script " + state->status + " | session=" + to_string(state->session) + " | steps=" + to_string(state->index) + "/" + to_string(state->script.steps.size()) + " | queued=" + to_string(state->queued);
    }
    if (action != "script-check" && action != "script-run") return "Unknown script command. Use script-help.";
    uint64_t session = 0;
    if (action == "script-run") {
        string number;
        input >> number;
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), session);
        if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || !session) return "A positive session number is required.";
        if (state->running) return "A script is already running. Use script-stop first.";
    }
    string path;
    std::getline(input >> std::ws, path);
    if (!path.empty() && path.back() == '\r') path.pop_back();
    if (path.empty()) return "A script file path is required.";
    const auto script = load_experiment_script(path);
    if (!script) return script.error();
    if (action == "script-check") return "Script valid: " + to_string(script->steps.size()) + " steps, " + to_string(script->sends) + " sends, " + to_string(script->duration_ms) + " ms scheduled delay including send spacing. Nothing sent.";
    state->script = *script;
    state->session = session;
    state->index = state->queued = 0;
    state->running = true;
    state->status = "running";
    ++state->generation;
    state->schedule(0);
    return "Script started for session " + to_string(session) + ". Use script-stop to cancel future steps.";
}

}
