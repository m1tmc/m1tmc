#include "control/ExperimentScript.hpp"
#include "control/ConsoleCommand.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"

#include <charconv>
#include <fstream>
#include <sstream>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;
using std::uint64_t;

expected<ExperimentScript, string> parse_experiment_script(string_view text) {
    if (text.size() > 65536) return unexpected("Script exceeds 64 KiB.");
    ExperimentScript script;
    std::istringstream input{string(text)};
    string line;
    std::size_t number = 0;
    while (std::getline(input, line)) {
        ++number;
        if (line.size() > 8192) return unexpected("Line " + std::to_string(number) + ": exceeds 8192 bytes.");
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == string::npos) continue;
        line.erase(0, first);
        const auto last = line.find_last_not_of(" \t");
        line.erase(last + 1);
        ExperimentStep step;
        step.line = number;
        const auto split = line.find_first_of(" \t");
        const auto action = line.substr(0, split);
        const auto argument = split == string::npos ? string{} : line.substr(split + 1);
        const auto error = [&](string reason) { return unexpected("Line " + std::to_string(number) + ": " + reason); };
        if (action == "wait") {
            std::istringstream tokens(argument);
            string value, extra;
            tokens >> value;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), step.wait_ms);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !step.wait_ms || step.wait_ms > 10000 || (tokens >> extra)) return error("wait requires 1..10000 milliseconds.");
            script.duration_ms += step.wait_ms;
        } else if (action == "send") {
            const auto command = parse_console_command("send 1 " + argument);
            if (!command) return error(command.error());
            if (command->packet.payload.size() > 4096) return error("Packet payload exceeds 4 KiB.");
            if (!decode_typed_play_packet(command->packet, {772, ProtocolState::Play, command->direction})) return error("Known packet payload failed validation.");
            step.direction = command->direction;
            step.packet = command->packet;
            if (++script.sends > 64) return error("Script exceeds 64 sends.");
            script.duration_ms += 100;
        } else return error("Only send <c2s|s2c> <packet-id> <hex|-> and wait <milliseconds> are supported.");
        if (script.duration_ms > 60000) return error("Scheduled waits and send spacing exceed 60 seconds.");
        if (script.steps.size() == 256) return error("Script exceeds 256 steps.");
        script.steps.push_back(std::move(step));
    }
    if (script.steps.empty() || !script.sends) return unexpected("Script requires at least one send.");
    return script;
}

expected<ExperimentScript, string> load_experiment_script(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return unexpected("Script must be a readable regular file.");
    std::ifstream input(path, std::ios::binary);
    if (!input) return unexpected("Cannot open script.");
    string text(65537, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    const auto count = input.gcount();
    if (input.bad()) return unexpected("Script read failed.");
    if (count > 65536) return unexpected("Script exceeds 64 KiB.");
    text.resize(static_cast<std::size_t>(count));
    return parse_experiment_script(text);
}

}
