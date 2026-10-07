#include "control/ExperimentScript.hpp"
#include "control/ConsoleCommand.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <charconv>
#include <fstream>
#include <map>
#include <algorithm>
#include <sstream>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;
using std::uint64_t;

namespace {

bool template_name(string_view name) {
    const auto letter = [](char value) { return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_'; };
    return !name.empty() && name.size() <= 32 && letter(name.front()) && name != "c2s" && name != "s2c" && std::all_of(name.begin(), name.end(), [&](char value) { return letter(value) || (value >= '0' && value <= '9'); });
}

expected<ConsoleCommand, string> script_packet(string_view text) {
    auto command = parse_console_command("send 1 " + string(text));
    if (!command) return unexpected(command.error());
    if (command->packet.payload.size() > 4096) return unexpected("Packet payload exceeds 4 KiB.");
    if (!decode_typed_play_packet(command->packet, {772, ProtocolState::Play, command->direction})) return unexpected("Known packet payload failed validation.");
    return command;
}

}

expected<ExperimentScript, string> parse_experiment_script(string_view text) {
    if (text.size() > 65536) return unexpected("Script exceeds 64 KiB.");
    ExperimentScript script;
    std::map<string, ConsoleCommand> templates;
    std::size_t template_bytes = 0;
    std::size_t statements = 0;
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
        if (++statements > 256) return error("Script exceeds 256 statements.");
        if (action == "packet" || action == "set") {
            std::istringstream tokens(argument);
            string name, value;
            tokens >> name;
            std::getline(tokens >> std::ws, value);
            if (!template_name(name)) return error("Template names require 1..32 ASCII letters, digits or underscores, starting with a letter/underscore; c2s and s2c are reserved.");
            const auto found = templates.find(name);
            if (action == "packet") {
                if (found != templates.end()) return error("Template already exists: " + name);
                if (templates.size() == 32) return error("Script exceeds 32 templates.");
                const auto command = script_packet(value);
                if (!command) return error(command.error());
                if (template_bytes + command->packet.payload.size() > 65536) return error("Template payloads exceed 64 KiB.");
                template_bytes += command->packet.payload.size();
                templates.emplace(name, *command);
            } else {
                if (found == templates.end()) return error("Unknown template: " + name);
                auto& command = found->second;
                const PacketContext context{772, ProtocolState::Play, command.direction};
                const auto edited = edit_packet_field(command.packet, context, value);
                if (!edited) return error(edited.error());
                if (edited->size() > 4096) return error("Edited template payload exceeds 4 KiB.");
                if (!decode_typed_play_packet({command.packet.identifier, *edited}, context)) return error("Edited known packet payload failed validation.");
                const auto size = template_bytes - command.packet.payload.size() + edited->size();
                if (size > 65536) return error("Template payloads exceed 64 KiB.");
                template_bytes = size;
                command.packet.payload = *edited;
            }
            continue;
        }
        if (action == "await") {
            std::istringstream tokens(argument);
            string direction, identifier, timeout;
            tokens >> direction >> identifier >> timeout;
            uint64_t milliseconds = 0;
            const auto parsed = std::from_chars(timeout.data(), timeout.data() + timeout.size(), milliseconds);
            if (parsed.ec != std::errc{} || parsed.ptr != timeout.data() + timeout.size() || !milliseconds || milliseconds > 10000) return error("await requires a direction, packet ID and 1..10000 millisecond timeout.");
            const auto command = parse_console_command("send 1 " + direction + " " + identifier + " -");
            if (!command) return error(command.error());
            std::getline(tokens >> std::ws, step.condition);
            if (!step.condition.empty() && !parse_console_command("set-field 1 1 " + step.condition)) return error("Condition requires path=value.");
            step.direction = command->direction;
            step.packet.identifier = command->packet.identifier;
            step.await_ms = milliseconds;
            script.duration_ms += milliseconds;
        } else if (action == "wait") {
            std::istringstream tokens(argument);
            string value, extra;
            tokens >> value;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), step.wait_ms);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !step.wait_ms || step.wait_ms > 10000 || (tokens >> extra)) return error("wait requires 1..10000 milliseconds.");
            script.duration_ms += step.wait_ms;
        } else if (action == "send") {
            std::istringstream tokens(argument);
            string name, extra;
            tokens >> name;
            if (!(tokens >> extra)) {
                const auto found = templates.find(name);
                if (found == templates.end()) return error("Unknown template: " + name);
                step.direction = found->second.direction;
                step.packet = found->second.packet;
            } else {
                const auto command = script_packet(argument);
                if (!command) return error(command.error());
                step.direction = command->direction;
                step.packet = command->packet;
            }
            if (++script.sends > 64) return error("Script exceeds 64 sends.");
            script.duration_ms += 100;
        } else return error("Use packet <name> <direction> <id> <hex|->, set <name> <path>=<value>, send <name>, raw send, wait <milliseconds>, or await <direction> <id> <timeout-ms> [path=value].");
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
