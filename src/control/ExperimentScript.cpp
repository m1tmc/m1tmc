#include "control/ExperimentScript.hpp"
#include "control/ExperimentValue.hpp"
#include "control/ExperimentFlow.hpp"
#include "control/PacketInjection.hpp"
#include "control/PacketHex.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <charconv>
#include <fstream>
#include <map>
#include <set>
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

struct ScriptPacket {
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
};

expected<ScriptPacket, string> script_packet(string_view text) {
    std::istringstream input{string(text)};
    string direction, identifier, hex, extra;
    if (!(input >> direction >> identifier >> hex) || (input >> extra)) return unexpected("Use <c2s|s2c> <packet-id> <hex-payload|->.");
    const auto selector = parse_packet_selector(direction, identifier);
    if (!selector) return unexpected(selector.error());
    const auto payload = parse_packet_hex(hex);
    if (!payload) return unexpected(payload.error());
    if (payload->size() > 4096) return unexpected("Packet payload exceeds 4 KiB.");
    ScriptPacket result{selector->direction, {selector->identifier, *payload}};
    if (!decode_typed_play_packet(result.packet, {772, ProtocolState::Play, result.direction})) return unexpected("Known packet payload failed validation.");
    return result;
}

bool field_assignment(string_view text) {
    const auto equals = text.find('=');
    return equals != string_view::npos && equals != 0 && equals + 1 != text.size();
}

}

expected<ExperimentScript, string> parse_experiment_script(string_view text) {
    if (text.size() > 65536) return unexpected("Script exceeds 64 KiB.");
    ExperimentScript script;
    std::map<string, ScriptPacket> templates;
    std::set<string> captured_templates;
    std::size_t template_bytes = 0;
    std::size_t statements = 0;
    ExperimentVariables variables;
    bool matched_packet = false;
    struct Branch {
        std::size_t start;
        std::optional<std::size_t> alternative;
        bool matched_before;
        bool matched_then = false;
    };
    std::vector<Branch> branches;
    const auto expanded = expand_experiment_repeats(text);
    if (!expanded) return unexpected(expanded.error());
    for (const auto& source : *expanded) {
        const auto& line = source.text;
        const auto number = source.number;
        ExperimentStep step;
        step.line = number;
        const auto split = line.find_first_of(" \t");
        const auto action = line.substr(0, split);
        const auto argument = split == string::npos ? string{} : line.substr(split + 1);
        const auto error = [&](string reason) { return unexpected("Line " + std::to_string(number) + ": " + reason); };
        if (++statements > 256) return error("Script exceeds 256 statements.");
        if (action == "if") {
            const auto checked = evaluate_experiment_condition(argument, variables, true);
            if (!checked) return error(checked.error());
            step.action = ExperimentAction::If;
            step.expression = argument;
            branches.push_back({script.steps.size(), {}, matched_packet});
            script.steps.push_back(std::move(step));
            continue;
        }
        if (action == "else") {
            auto& branch = branches.back();
            branch.matched_then = matched_packet;
            matched_packet = branch.matched_before;
            branch.alternative = script.steps.size();
            script.steps[branch.start].jump = script.steps.size() + 1;
            step.action = ExperimentAction::Else;
            script.steps.push_back(std::move(step));
            continue;
        }
        if (action == "endif") {
            const auto branch = branches.back();
            script.steps[branch.alternative.value_or(branch.start)].jump = script.steps.size();
            matched_packet = matched_packet && (branch.alternative ? branch.matched_then : branch.matched_before);
            branches.pop_back();
            continue;
        }
        if (action == "capture-packet") {
            std::istringstream tokens(argument);
            string extra;
            tokens >> step.name;
            if (!matched_packet || !template_name(step.name) || (tokens >> extra)) return error("Use capture-packet <template> after an await.");
            const auto found = templates.find(step.name);
            if (found == templates.end()) {
                if (!branches.empty()) return error("Create a template before updating it inside a conditional block.");
                if (templates.size() == 32) return error("Script exceeds 32 templates.");
                templates.emplace(step.name, ScriptPacket{});
            } else {
                template_bytes -= found->second.packet.payload.size();
                found->second = ScriptPacket{};
            }
            captured_templates.insert(step.name);
            step.action = ExperimentAction::CapturePacket;
            script.steps.push_back(std::move(step));
            continue;
        }
        if (action == "capture" || action == "let" || action == "set-value") {
            std::istringstream tokens(argument);
            tokens >> step.name;
            if (!experiment_name(step.name)) return error("Invalid variable or template name.");
            if (action == "set-value") {
                tokens >> step.field;
                if (!templates.contains(step.name) || step.field.empty()) return error("set-value requires a declared template and field path.");
                step.action = ExperimentAction::SetValue;
                std::getline(tokens >> std::ws, step.expression);
            } else if (action == "capture") {
                string extra;
                tokens >> step.field;
                if (!matched_packet || step.field.empty() || (tokens >> extra)) return error("capture requires a preceding await and one field path.");
                step.action = ExperimentAction::Capture;
            } else {
                string equals;
                tokens >> equals;
                if (equals != "=") return error("Use let <name> = <expression>.");
                step.action = ExperimentAction::Let;
                std::getline(tokens >> std::ws, step.expression);
            }
            if (action != "capture") {
                const auto value = evaluate_experiment_value(step.expression, variables, true);
                if (!value) return error(value.error());
            }
            if (action != "set-value") {
                if (!branches.empty() && !variables.contains(step.name)) return error("Initialize variables before using them inside conditional blocks.");
                if (!variables.contains(step.name) && variables.size() == 32) return error("Script exceeds 32 variables.");
                variables[step.name] = 0;
            }
            script.steps.push_back(std::move(step));
            continue;
        }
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
                step.action = ExperimentAction::Packet;
                step.name = name;
                step.packet = command->packet;
                step.direction = command->direction;
            } else {
                if (found == templates.end()) return error("Unknown template: " + name);
                if (captured_templates.contains(name)) {
                    if (!field_assignment(value)) return error("Use set <template> <path>=<value>.");
                    step.action = ExperimentAction::Set;
                    step.name = name;
                    step.expression = value;
                    script.steps.push_back(std::move(step));
                    continue;
                }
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
                step.action = ExperimentAction::Set;
                step.name = name;
                step.expression = value;
            }
            script.steps.push_back(std::move(step));
            continue;
        }
        if (action == "replace-next") {
            std::istringstream tokens(argument);
            string timeout, extra;
            tokens >> step.name >> timeout;
            const auto parsed = std::from_chars(timeout.data(), timeout.data() + timeout.size(), step.wait_ms);
            if (!templates.contains(step.name) || parsed.ec != std::errc{} || parsed.ptr != timeout.data() + timeout.size() || step.wait_ms < 100 || step.wait_ms > 10000 || (tokens >> extra)) return error("Use replace-next <template> <100..10000 timeout-ms>.");
            step.action = ExperimentAction::Replace;
            if (++script.sends > 64) return error("Script exceeds 64 sends/replacements.");
            script.duration_ms += step.wait_ms + 100;
        } else if (action == "await") {
            std::istringstream tokens(argument);
            string direction, identifier, timeout;
            tokens >> direction >> identifier >> timeout;
            uint64_t milliseconds = 0;
            const auto parsed = std::from_chars(timeout.data(), timeout.data() + timeout.size(), milliseconds);
            if (parsed.ec != std::errc{} || parsed.ptr != timeout.data() + timeout.size() || !milliseconds || milliseconds > 10000) return error("await requires a direction, packet ID and 1..10000 millisecond timeout.");
            const auto command = parse_packet_selector(direction, identifier);
            if (!command) return error(command.error());
            std::getline(tokens >> std::ws, step.condition);
            if (!step.condition.empty() && !field_assignment(step.condition)) return error("Condition requires path=value.");
            step.direction = command->direction;
            step.packet.identifier = command->identifier;
            step.await_ms = milliseconds;
            matched_packet = true;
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
                step.name = name;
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
        } else return error("Use packet <name> <direction> <id> <hex|->, set <name> <path>=<value>, send <name>, raw send, wait <milliseconds>, or await <direction> <id> <timeout-ms> [path=value], capture <variable> <path>, let <variable> = <expression>, set-value <template> <path> <expression>, or capture-packet <template>.");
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
