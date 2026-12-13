// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentScript.hpp"

#include "control/ExperimentFlow.hpp"
#include "control/ExperimentValue.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketInjection.hpp"
#include "control/PacketReplacement.hpp"
#include "platform/Files.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

#include <charconv>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace m1tmc {

using std::expected;
using std::istringstream;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t maximum_templates = 32;
constexpr size_t maximum_variables = 32;
constexpr size_t maximum_sends = 64;
constexpr uint64_t maximum_duration_ms = 60000;

struct PacketTemplate {
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
};

bool valid_template_name(string_view name) {
    return experiment_name(name) && name != "c2s" && name != "s2c";
}

bool field_assignment(string_view text) {
    const auto equals = text.find('=');
    return equals != string_view::npos && equals != 0 && equals + 1 != text.size();
}

bool parse_unsigned_integer(string_view text, uint64_t& value) {
    if (text.empty()) {
        return false;
    }

    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);

    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

expected<PacketTemplate, string> parse_script_packet(string_view text, std::int32_t protocol_version) {
    istringstream input{string(text)};
    string direction;
    string identifier;
    string hex;
    string extra;

    if (!(input >> direction >> identifier >> hex) || (input >> extra)) {
        return unexpected("Use <c2s|s2c> <packet-id> <hex-payload|->.");
    }

    const auto selector = parse_packet_selector(direction, identifier);

    if (!selector) {
        return unexpected(selector.error());
    }

    const auto payload = parse_packet_hex(hex);

    if (!payload) {
        return unexpected(payload.error());
    }

    if (payload->size() > MAXIMUM_SCRIPT_PACKET_BYTES) {
        return unexpected("Packet payload exceeds 4 KiB.");
    }

    PacketTemplate result{selector->direction, {selector->identifier, *payload}};
    const PacketContext context{protocol_version, ProtocolState::Play, result.direction};

    if (!validate_play_packet(result.packet, context)) {
        return unexpected("Known packet payload failed validation.");
    }

    return result;
}

class ScriptParser {
public:
    expected<ExperimentScript, string> parse(const vector<ExperimentSourceLine>& lines) {
        size_t statements = 0;

        for (const auto& source : lines) {
            const string& line = source.text;
            const auto split = line.find_first_of(" \t");
            const auto action = line.substr(0, split);
            string argument;

            if (split != string::npos) {
                argument = line.substr(split + 1);
            }

            if (action == "protocol") {
                if (statements ||
                    protocol_declared ||
                    !script.observations.empty()) {
                    return unexpected("Line " + to_string(source.number) + ": Protocol must be declared once, before all commands.");
                }

                istringstream fields(argument);
                string version;
                string extra;

                if (!(fields >> version) || (fields >> extra)) {
                    return unexpected("Line " + to_string(source.number) + ": Use protocol <number>.");
                }

                const auto parsed = std::from_chars(version.data(), version.data() + version.size(), script.protocol_version);

                if (parsed.ec != std::errc{} ||
                    parsed.ptr != version.data() + version.size() ||
                    !is_supported_interception_protocol(script.protocol_version)) {
                    return unexpected("Line " + to_string(source.number) + ": Protocol must select a bundled supported version.");
                }

                protocol_declared = true;
                continue;
            }

            if (action == "budget") {
                istringstream fields(argument);
                string value;
                string extra;
                uint64_t budget = 0;

                if (statements ||
                    budget_declared ||
                    !script.observations.empty() ||
                    !(fields >> value) ||
                    (fields >> extra) ||
                    !parse_unsigned_integer(value, budget) ||
                    !budget ||
                    budget > MAXIMUM_SCRIPT_EXECUTION_BUDGET) {
                    return unexpected("Line " + to_string(source.number) + ": budget requires 1..16384 executed steps, once before commands.");
                }

                script.execution_budget = budget;
                budget_declared = true;
                continue;
            }

            if (action == "input") {
                istringstream tokens(argument);
                string name;
                string type;
                string extra;
                tokens >> name >> type;

                const auto placeholder = experiment_input_placeholder(type);

                if (statements ||
                    !script.observations.empty() ||
                    !script.event_input.empty() ||
                    !experiment_name(name) ||
                    !placeholder ||
                    inputs.contains(name) ||
                    inputs.size() - calls >= maximum_variables ||
                    (tokens >> extra)) {
                    return unexpected("input requires a unique name and native type before commands; external inputs cannot be combined with event handlers.");
                }
                script.input_types.emplace(name, type);

                inputs.emplace(name, *placeholder);
                has_packet_inputs = true;
                continue;
            }

            if (action == "event-packet" || action == "event-region") {
                istringstream tokens(argument);
                string name;
                string extra;

                if (statements ||
                    !script.input_types.empty() ||
                    !script.event_input.empty() ||
                    !script.observations.empty() ||
                    !(tokens >> name) ||
                    !experiment_name(name)) {
                    return unexpected("event-packet requires one named input before all commands.");
                }

                if (action == "event-region") {
                    std::getline(tokens >> std::ws, extra);

                    const auto region = parse_experiment_region(nlohmann::json::parse(extra, nullptr, false));

                    if (!region) {
                        return unexpected(region.error());
                    }

                    script.region = *region;
                } else if (tokens >> extra) {
                    return unexpected("event-packet requires one named input before all commands.");
                }

                script.event_input = name;

                inputs.emplace(name, nlohmann::json::object());
                has_packet_inputs = true;
                continue;
            }

            if (action == "show-any") {
                istringstream tokens(argument);
                string type;
                string expression;
                tokens >> type;
                std::getline(tokens >> std::ws, expression);

                auto value = nlohmann::json::parse(expression, nullptr, false);

                const auto checked = evaluate_experiment_input(value, variables, true, inputs);

                if (!branches.empty() ||
                    !loops.empty() ||
                    script.observations.size() == 32 ||
                    !checked ||
                    !experiment_input_matches(*checked, type)) {
                    return unexpected("Line " + to_string(source.number) + ": Show Any requires an available native value after all workflow actions, within 32 observations.");
                }

                script.observations.emplace(source.number, std::pair{type, std::move(value)});
                continue;
            }

            if (!script.observations.empty()) {
                return unexpected("Show Any observations follow all workflow actions.");
            }

            if (++statements > MAXIMUM_SCRIPT_STATEMENTS) {
                return unexpected("Line " + to_string(source.number) + ": Script exceeds 256 statements.");
            }

            ExperimentStep step;
            step.line = source.number;

            const auto weight = execution_weight;
            const auto sends_before = script.sends;
            const auto duration_before = script.duration_ms;

            const auto parsed = parse_command(step, action, argument);

            if (!parsed) {
                return unexpected("Line " + to_string(source.number) + ": " + parsed.error());
            }

            if (action == "endif") {
                continue;
            }

            executed_steps += step.action == ExperimentAction::While ? weight * (step.maximum_items + 1) : weight;
            script.sends += (script.sends - sends_before) * (weight - 1);
            script.duration_ms += (script.duration_ms - duration_before) * (weight - 1);

            if (executed_steps > script.execution_budget) {
                return unexpected("Line " + to_string(source.number) + ": Loop bounds require " + to_string(executed_steps) + " executed steps; configured budget is " + to_string(script.execution_budget) + ".");
            }

            if (script.sends > maximum_sends) {
                return unexpected("Line " + to_string(source.number) + ": Loop bounds exceed 64 sends/replacements.");
            }

            script.steps.push_back(std::move(step));
        }

        const bool inline_interception = std::any_of(script.steps.begin(), script.steps.end(), [](const auto& step) {
            return step.action == ExperimentAction::Replace && step.input.has_value();
        });

        if (!script.input_types.empty() && inline_interception) {
            return unexpected("External Script inputs cannot be retained by an interception rule.");
        }

        if (inline_interception && (script.steps.size() != 1 || !script.observations.empty())) {
            return unexpected("Inline interception must be the only script operation.");
        }

        if (script.duration_ms > maximum_duration_ms) {
            const bool local_calls_only = script.duration_ms == calls * SCRIPT_JAVASCRIPT_TIMEOUT_MS && !experiment_requires_session(script);

            if (!local_calls_only) {
                return unexpected("Scheduled waits, calls and send spacing exceed 60 seconds.");
            }
        }

        if (script.observations.empty() && (script.steps.empty() || (!script.sends && !has_packet_inputs && !calls))) {
            return unexpected("Script requires at least one send.");
        }

        if (!script.event_input.empty() && std::any_of(script.steps.begin(), script.steps.end(), [](const auto& step) {
                return step.action != ExperimentAction::Store &&
                    step.action != ExperimentAction::If &&
                    step.action != ExperimentAction::Else &&
                    step.action != ExperimentAction::ForEach &&
                    step.action != ExperimentAction::EndForEach &&
                    step.action != ExperimentAction::While &&
                    step.action != ExperimentAction::EndWhile &&
                    step.action != ExperimentAction::Wait &&
                    step.action != ExperimentAction::NetworkDelay;
            })) {
            return unexpected("Packet event handlers support native state, conditions, collections, bounded loops and waits only. Nothing executed.");
        }

        return std::move(script);
    }

private:
    struct Branch {
        size_t start;
        optional<size_t> alternative;
        bool matched_before;
        bool matched_then = false;
    };

    struct Loop {
        size_t start;
        size_t weight;
        string name;
    };

    expected<void, string> begin_loop(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string limit;

        const bool conditional = step.action == ExperimentAction::While;

        if (conditional) {
            tokens >> limit;
        } else {
            tokens >> step.name >> step.field >> limit;
        }

        uint64_t count = 0;
        const auto placeholder = experiment_input_placeholder(conditional ? "boolean" : step.field);
        const auto key = "loop:" + step.name;

        if (!parse_unsigned_integer(limit, count) ||
            !count ||
            count > (conditional ? MAXIMUM_SCRIPT_EXECUTION_BUDGET : MAXIMUM_SCRIPT_LOOP_ITEMS)) {
            return unexpected(conditional ? "while-input requires a 1..16384 iteration ceiling and a boolean input." : "foreach requires a 1..1024 item limit.");
        }

        if (!conditional && (!experiment_name(step.name) || !placeholder || inputs.contains(key) || inputs.size() - calls >= maximum_variables)) {
            return unexpected("foreach requires a unique name, element type and an available input binding.");
        }

        string source;
        std::getline(tokens >> std::ws, source);

        const auto expression = nlohmann::json::parse(source, nullptr, false);

        const auto checked = evaluate_experiment_input(expression, variables, true, inputs);

        if (!checked || !experiment_input_matches(*checked, conditional ? "boolean" : "list")) {
            return unexpected(checked ? (conditional ? "While requires a boolean input." : "For each requires a list input.") : checked.error());
        }

        if (execution_weight > script.execution_budget / count) {
            return unexpected("Nested loop bounds exceed the configured " + to_string(script.execution_budget) + "-step execution budget.");
        }

        if (!conditional) {
            inputs[key] = nlohmann::json{{"type", step.field}, {"item", *placeholder}, {"index", 0}};
        }

        loops.push_back({script.steps.size(), execution_weight, step.name});
        execution_weight *= count;

        step.maximum_items = count;
        step.input = expression;

        return {};
    }

    void end_loop(ExperimentStep& step) {
        const auto loop = loops.back();
        script.steps[loop.start].jump = script.steps.size() + 1;

        const bool conditional = script.steps[loop.start].action == ExperimentAction::While;

        step.action = conditional ? ExperimentAction::EndWhile : ExperimentAction::EndForEach;
        step.jump = loop.start + (conditional ? 0 : 1);

        if (!conditional) {
            inputs.erase("loop:" + loop.name);
        }

        execution_weight = loop.weight;
        matched_packet = false;
        loops.pop_back();
    }

    expected<void, string> parse_command(ExperimentStep& step, string_view action, const string& argument) {
        if (action == "foreach" || action == "while-input") {
            step.action = action == "foreach" ? ExperimentAction::ForEach : ExperimentAction::While;
            return begin_loop(step, argument);
        }

        if (action == "endfor" || action == "endwhile") {
            end_loop(step);

            return {};
        }

        if (action == "if-input" || action == "set-input" || action == "let-input") {
            return typed_input(step, action, argument);
        }

        if (action == "store" || action == "initialize-state") {
            step.initialize = action == "initialize-state";
            if (step.initialize && script.event_input.empty()) {
                return unexpected("initialize-state requires a packet event invocation.");
            }
            return store(step, argument);
        }

        if (action == "javascript") {
            return javascript(step, argument);
        }

        if (action == "if") {
            return begin_branch(step, argument);
        }

        if (action == "else") {
            begin_alternative(step);

            return {};
        }

        if (action == "endif") {
            end_branch();

            return {};
        }

        if (action == "packet") {
            return declare_packet(step, argument);
        }

        if (action == "set") {
            return edit_template(step, argument);
        }

        if (action == "capture-packet") {
            return capture_packet(step, argument);
        }

        if (action == "capture" ||
            action == "let" ||
            action == "set-value") {
            return parse_variable_command(step, action, argument);
        }

        if (action == "intercept") {
            istringstream tokens(argument);
            string direction;
            string identifier;
            string timeout;

            tokens >> direction >> identifier >> timeout;

            const auto selector = parse_packet_selector(direction, identifier);

            if (!selector ||
                !parse_unsigned_integer(timeout, step.wait_ms) ||
                step.wait_ms < MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS ||
                step.wait_ms > MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS) {
                return unexpected("Use intercept <c2s|s2c> <packet-id> <100..10000 timeout-ms> <rule-json>.");
            }

            string source;
            std::getline(tokens >> std::ws, source);

            nlohmann::json value;

            try {
                value = nlohmann::json::parse(
                    source,
                    [](int depth, nlohmann::json::parse_event_t, nlohmann::json&) {
                        if (depth > 24) {
                            throw std::runtime_error("Interception JSON exceeds its nesting limit.");
                        }

                        return true;
                    },
                    false);
            } catch (const std::runtime_error&) {
                return unexpected("Interception JSON exceeds its nesting limit.");
            }

            const auto rule = parse_packet_replacement_rule(value);

            if (!rule) {
                return unexpected(rule.error());
            }

            step.action = ExperimentAction::Replace;
            step.direction = selector->direction;
            step.packet.identifier = selector->identifier;
            step.input = value;

            ++script.sends;

            script.duration_ms += rule->continuous ? 0 : step.wait_ms;

            return {};
        }

        if (action == "replace-next") {
            return replace_next(step, argument);
        }

        if (action == "await-packet") {
            istringstream tokens(argument);
            string rest;
            tokens >> step.name;
            std::getline(tokens >> std::ws, rest);

            if (!branches.empty() ||
                !loops.empty() ||
                !experiment_name(step.name) ||
                inputs.contains(step.name) ||
                inputs.size() - calls >= maximum_variables) {
                return unexpected("Packet inputs require unique names outside conditionals and loops, within the 32-input limit.");
            }

            const auto parsed = await_packet(step, rest);

            if (parsed) {
                inputs.emplace(step.name, nlohmann::json::object());
                has_packet_inputs = true;
            }

            return parsed;
        }

        if (action == "await") {
            return await_packet(step, argument);
        }

        if (action == "network-delay") {
            const auto configuration = nlohmann::json::parse(argument, nullptr, false);

            if (!configuration.is_object() ||
                configuration.empty() ||
                configuration.size() > 2) {
                return unexpected("Network Delay requires a numeric input for c2s, s2c or both.");
            }

            for (const auto& [direction, expression] : configuration.items()) {
                const auto checked = evaluate_experiment_input(expression, variables, true, inputs);

                if ((direction != "c2s" && direction != "s2c") ||
                    !checked ||
                    !checked->is_number()) {
                    return unexpected("Network Delay requires a numeric input for c2s, s2c or both.");
                }

                if (expression.is_number()) {
                    const double value = expression.get<double>();

                    if (!std::isfinite(value) ||
                        value < 0 ||
                        value > 10000 ||
                        std::floor(value) != value) {
                        return unexpected("Network Delay requires whole milliseconds in 0..10000.");
                    }
                }
            }

            step.action = ExperimentAction::NetworkDelay;
            step.input = configuration;
            has_packet_inputs = true;

            return {};
        }

        if (action == "wait") {
            return wait(step, argument);
        }

        if (action == "send") {
            return send_packet(step, argument);
        }

        return unexpected("Use packet <name> <direction> <id> <hex|->, set <name> <path>=<value>, send <name>, raw send, wait <milliseconds>, or await <direction> <id> <timeout-ms> [path=value], capture <variable> <path>, let <variable> = <expression>, set-value <template> <path> <expression>, or capture-packet <template>.");
    }

    expected<void, string> store(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        tokens >> step.name >> step.field;

        const auto placeholder = experiment_input_placeholder(step.field);

        if (!experiment_name(step.name) || !placeholder) {
            return unexpected("store requires a variable name and supported value type.");
        }

        const auto key = "state:" + step.name;

        if (!inputs.contains(key) && (!branches.empty() || !loops.empty() || inputs.size() - calls >= maximum_variables)) {
            return unexpected("Initialize run variables outside conditionals and loops, within the shared 32-input limit.");
        }

        if (inputs.contains(key) && inputs.at(key).at("type") != step.field) {
            return unexpected("A run variable cannot change type.");
        }

        string source;
        std::getline(tokens >> std::ws, source);

        const auto expression = nlohmann::json::parse(source, nullptr, false);

        const auto checked = evaluate_experiment_input(expression, variables, true, inputs);

        if (!checked || !experiment_input_matches(*checked, step.field)) {
            return unexpected(checked ? "Run variable input differs from its declared type." : checked.error());
        }

        inputs[key] = nlohmann::json{{"type", step.field}, {"value", *placeholder}};

        step.action = ExperimentAction::Store;
        step.input = expression;

        return {};
    }

    expected<void, string> typed_input(ExperimentStep& step, string_view action, const string& argument) {
        istringstream tokens(argument);

        if (action != "if-input") {
            tokens >> step.name;

            if (!experiment_name(step.name)) {
                return unexpected("Invalid input target name.");
            }
        }

        if (action == "set-input") {
            tokens >> step.field;

            if (!templates.contains(step.name) || step.field.empty()) {
                return unexpected("set-input requires a declared template and field path.");
            }
        }

        string source;
        std::getline(tokens >> std::ws, source);

        const auto expression = nlohmann::json::parse(source, nullptr, false);

        const auto checked = evaluate_experiment_input(expression, variables, true, inputs);

        if (!checked) {
            return unexpected(checked.error());
        }

        if (action == "if-input") {
            if (!checked->is_boolean()) {
                return unexpected("if-input requires a boolean input.");
            }

            step.action = ExperimentAction::If;
            branches.push_back({script.steps.size(), {}, matched_packet});
        } else {
            if (!checked->is_number()) {
                return unexpected("Packet and numeric variable inputs require a number.");
            }

            step.action = action == "set-input" ? ExperimentAction::SetValue : ExperimentAction::Let;

            if (action == "let-input") {
                if (((!branches.empty() || !loops.empty()) && !variables.contains(step.name)) ||
                    (!variables.contains(step.name) && variables.size() == maximum_variables)) {
                    return unexpected("Initialize input variables outside conditionals and loops, within the 32-variable limit.");
                }

                variables[step.name] = 0;
            }
        }
        step.input = expression;

        return {};
    }

    expected<void, string> javascript(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);

        string source;
        tokens >> step.name;
        std::getline(tokens >> std::ws, source);

        const auto key = "call:" + step.name;

        if (!branches.empty() || !loops.empty() || !experiment_name(step.name) || inputs.contains(key) || calls >= maximum_variables) {
            return unexpected("JavaScript requires a unique call name outside conditional and loop blocks. Up to 32 calls are supported.");
        }

        using nlohmann::json;
        std::vector<std::set<string>> keys;
        bool duplicate = false;
        const auto definition = json::parse(source, [&](int, json::parse_event_t event, json& value) {
            if (event == json::parse_event_t::object_start) {
                keys.emplace_back();
            } else if (event == json::parse_event_t::object_end) {
                keys.pop_back();
            } else if (event == json::parse_event_t::key && !keys.back().insert(value.get<string>()).second) {
                duplicate = true;
            }

            return true;
        }, false);

        if (duplicate) {
            return unexpected("JavaScript declarations require unique property names.");
        }

        if (!definition.is_object() ||
            definition.size() != 3 ||
            !definition.contains("function") ||
            !definition["function"].is_string() ||
            definition["function"].get_ref<const string&>().empty() ||
            !definition.contains("inputs") ||
            !definition["inputs"].is_object() ||
            definition["inputs"].size() > 16) {
            return unexpected("Use javascript <name> with a function, up to 16 inputs and 1 to 16 named outputs.");
        }

        ExperimentJavaScript call;
        call.function = definition["function"].get<string>();
        call.legacy_numeric = definition.contains("output");

        if (call.legacy_numeric) {
            if (!definition["output"].is_string()) {
                return unexpected("A numeric JavaScript call requires one output name.");
            }

            call.outputs.emplace(definition["output"].get<string>(), "number");
        } else {
            if (!definition.contains("outputs") ||
                !definition["outputs"].is_object() ||
                definition["outputs"].empty() ||
                definition["outputs"].size() > 16) {
                return unexpected("Declare 1 to 16 named JavaScript outputs.");
            }

            for (const auto& [name, type] : definition["outputs"].items()) {
                if (!type.is_string()) {
                    return unexpected("Each JavaScript output needs a native type.");
                }

                call.outputs.emplace(name, type.get<string>());
            }
        }

        auto outputs = nlohmann::json::object();

        for (const auto& [name, type] : call.outputs) {
            const auto placeholder = experiment_input_placeholder(type);

            if (!experiment_name(name) || !placeholder) {
                return unexpected("Invalid JavaScript output name or type: " + name);
            }

            outputs[name] = *placeholder;
        }

        for (const auto& [name, input] : definition["inputs"].items()) {
            if (!experiment_name(name)) {
                return unexpected("Invalid JavaScript input name: " + name);
            }

            ExperimentArgument port;

            if (call.legacy_numeric && input.is_string()) {
                port.type = "number";
                port.expression = {{"numeric", input}};
            } else if (!call.legacy_numeric &&
                input.is_object() &&
                input.size() == 2 &&
                input.contains("type") &&
                input["type"].is_string() &&
                input.contains("value")) {
                port.type = input["type"].get<string>();
                port.expression = input["value"];
            } else {
                return unexpected("Invalid JavaScript input declaration: " + name);
            }

            const auto checked = evaluate_experiment_input(port.expression, variables, true, inputs);

            if (!checked || !experiment_input_matches(*checked, port.type)) {
                return unexpected("JavaScript input " + name + ": " + (checked ? "expected " + port.type : checked.error()));
            }

            call.inputs.emplace(name, std::move(port));
        }

        if (call.numeric_result()) {
            if (variables.contains(step.name) || variables.size() >= maximum_variables) {
                return unexpected("A numeric JavaScript result requires a new variable within the 32-variable limit.");
            }

            variables[step.name] = 0;
        }

        inputs.emplace(key, std::move(outputs));
        ++calls;

        step.action = ExperimentAction::JavaScript;
        step.javascript = std::move(call);
        script.duration_ms += SCRIPT_JAVASCRIPT_TIMEOUT_MS;

        return {};
    }

    expected<void, string> begin_branch(ExperimentStep& step, const string& expression) {
        const auto checked = evaluate_experiment_condition(expression, variables, true);

        if (!checked) {
            return unexpected(checked.error());
        }

        step.action = ExperimentAction::If;
        step.expression = expression;
        branches.push_back({script.steps.size(), {}, matched_packet});

        return {};
    }

    void begin_alternative(ExperimentStep& step) {
        auto& branch = branches.back();
        branch.matched_then = matched_packet;
        matched_packet = branch.matched_before;
        branch.alternative = script.steps.size();
        script.steps[branch.start].jump = script.steps.size() + 1;

        step.action = ExperimentAction::Else;
    }

    void end_branch() {
        const Branch branch = branches.back();
        const size_t jump_from = branch.alternative.value_or(branch.start);
        script.steps[jump_from].jump = script.steps.size();
        if (branch.alternative) {
            matched_packet = matched_packet && branch.matched_then;
        } else {
            matched_packet = matched_packet && branch.matched_before;
        }

        branches.pop_back();
    }

    expected<void, string> declare_packet(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string value;
        tokens >> step.name;
        std::getline(tokens >> std::ws, value);

        if (!valid_template_name(step.name)) {
            return unexpected("Template names require 1..32 ASCII letters, digits or underscores, starting with a letter/underscore; c2s and s2c are reserved.");
        }

        if (templates.contains(step.name)) {
            return unexpected("Template already exists: " + step.name);
        }

        if (templates.size() == maximum_templates) {
            return unexpected("Script exceeds 32 templates.");
        }

        const auto packet = parse_script_packet(value, script.protocol_version);

        if (!packet) {
            return unexpected(packet.error());
        }

        if (template_bytes + packet->packet.payload.size() > MAXIMUM_SCRIPT_BYTES) {
            return unexpected("Template payloads exceed 64 KiB.");
        }

        template_bytes += packet->packet.payload.size();

        templates.emplace(step.name, *packet);

        step.action = ExperimentAction::Packet;
        step.packet = packet->packet;

        step.direction = packet->direction;

        return {};
    }

    expected<void, string> edit_template(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        tokens >> step.name;
        std::getline(tokens >> std::ws, step.expression);

        if (!valid_template_name(step.name)) {
            return unexpected("Template names require 1..32 ASCII letters, digits or underscores, starting with a letter/underscore; c2s and s2c are reserved.");
        }

        const auto found = templates.find(step.name);

        if (found == templates.end()) {
            return unexpected("Unknown template: " + step.name);
        }

        step.action = ExperimentAction::Set;

        if (captured_templates.contains(step.name)) {
            if (!field_assignment(step.expression)) {
                return unexpected("Use set <template> <path>=<value>.");
            }

            return {};
        }

        auto& target = found->second;
        const PacketContext context{script.protocol_version, ProtocolState::Play, target.direction};
        const auto edited = edit_packet_field(target.packet, context, step.expression);

        if (!edited) {
            return unexpected(edited.error());
        }

        if (edited->size() > MAXIMUM_SCRIPT_PACKET_BYTES) {
            return unexpected("Edited template payload exceeds 4 KiB.");
        }

        if (!validate_play_packet({target.packet.identifier, *edited}, context)) {
            return unexpected("Edited known packet payload failed validation.");
        }

        const size_t size = template_bytes - target.packet.payload.size() + edited->size();

        if (size > MAXIMUM_SCRIPT_BYTES) {
            return unexpected("Template payloads exceed 64 KiB.");
        }

        template_bytes = size;
        target.packet.payload = *edited;

        return {};
    }

    expected<void, string> capture_packet(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string extra;
        tokens >> step.name;

        if (!matched_packet ||
            !valid_template_name(step.name) ||
            (tokens >> extra)) {
            return unexpected("Use capture-packet <template> after an await.");
        }

        const auto found = templates.find(step.name);

        if (found == templates.end()) {
            if (!branches.empty() || !loops.empty()) {
                return unexpected("Create a template before updating it inside a conditional or loop block.");
            }

            if (templates.size() == maximum_templates) {
                return unexpected("Script exceeds 32 templates.");
            }

            templates.emplace(step.name, PacketTemplate{});
        } else {
            template_bytes -= found->second.packet.payload.size();
            found->second = PacketTemplate{};
        }

        captured_templates.insert(step.name);

        step.action = ExperimentAction::CapturePacket;

        return {};
    }

    expected<void, string> parse_variable_command(ExperimentStep& step, string_view action, const string& argument) {
        istringstream tokens(argument);
        tokens >> step.name;

        if (!experiment_name(step.name)) {
            return unexpected("Invalid variable or template name.");
        }

        if (action == "set-value") {
            tokens >> step.field;

            if (!templates.contains(step.name) || step.field.empty()) {
                return unexpected("set-value requires a declared template and field path.");
            }

            step.action = ExperimentAction::SetValue;
            std::getline(tokens >> std::ws, step.expression);
        } else if (action == "capture") {
            string extra;
            tokens >> step.field;

            if (!matched_packet ||
                step.field.empty() ||
                (tokens >> extra)) {
                return unexpected("capture requires a preceding await and one field path.");
            }

            step.action = ExperimentAction::Capture;
        } else {
            string equals;
            tokens >> equals;
            if (equals != "=") {
                return unexpected("Use let <name> = <expression>.");
            }

            step.action = ExperimentAction::Let;
            std::getline(tokens >> std::ws, step.expression);
        }

        if (action != "capture") {
            const auto checked = evaluate_experiment_value(step.expression, variables, true);

            if (!checked) {
                return unexpected(checked.error());
            }
        }

        if (action != "set-value") {
            if ((!branches.empty() || !loops.empty()) && !variables.contains(step.name)) {
                return unexpected("Initialize variables before using them inside conditional or loop blocks.");
            }

            if (!variables.contains(step.name) && variables.size() == maximum_variables) {
                return unexpected("Script exceeds 32 variables.");
            }

            variables[step.name] = 0;
        }

        return {};
    }

    expected<void, string> replace_next(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string timeout;
        string extra;
        tokens >> step.name >> timeout;

        if (!templates.contains(step.name) ||
            !parse_unsigned_integer(timeout, step.wait_ms) ||
            step.wait_ms < MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS ||
            step.wait_ms > MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS ||
            (tokens >> extra)) {
            return unexpected("Use replace-next <template> <100..10000 timeout-ms>.");
        }

        step.action = ExperimentAction::Replace;

        if (++script.sends > maximum_sends) {
            return unexpected("Script exceeds 64 sends/replacements.");
        }

        script.duration_ms += step.wait_ms + SCRIPT_SEND_SPACING_MS;

        return {};
    }

    expected<void, string> await_packet(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string direction;
        string identifier;
        string timeout;

        tokens >> direction >> identifier >> timeout;

        uint64_t milliseconds = 0;

        if (!parse_unsigned_integer(timeout, milliseconds) ||
            !milliseconds ||
            milliseconds > MAXIMUM_SCRIPT_WAIT_MS) {
            return unexpected("await requires a direction, packet ID and 1..10000 millisecond timeout.");
        }

        const auto selector = parse_packet_selector(direction, identifier);

        if (!selector) {
            return unexpected(selector.error());
        }

        std::getline(tokens >> std::ws, step.condition);

        if (!step.condition.empty() && !field_assignment(step.condition)) {
            return unexpected("Condition requires path=value.");
        }

        step.action = ExperimentAction::Await;
        step.direction = selector->direction;
        step.packet.identifier = selector->identifier;
        step.await_ms = milliseconds;
        matched_packet = true;

        script.duration_ms += milliseconds;

        return {};
    }

    expected<void, string> wait(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string value;
        string extra;
        tokens >> value;

        if (!parse_unsigned_integer(value, step.wait_ms) ||
            !step.wait_ms ||
            step.wait_ms > MAXIMUM_SCRIPT_WAIT_MS ||
            (tokens >> extra)) {
            return unexpected("wait requires 1..10000 milliseconds.");
        }

        step.action = ExperimentAction::Wait;

        script.duration_ms += step.wait_ms;

        return {};
    }

    expected<void, string> send_packet(ExperimentStep& step, const string& argument) {
        istringstream tokens(argument);
        string name;
        string extra;
        tokens >> name;

        if (!(tokens >> extra)) {
            const auto found = templates.find(name);

            if (found == templates.end()) {
                return unexpected("Unknown template: " + name);
            }

            step.name = name;
            step.direction = found->second.direction;
            step.packet = found->second.packet;
        } else {
            const auto packet = parse_script_packet(argument, script.protocol_version);

            if (!packet) {
                return unexpected(packet.error());
            }

            step.direction = packet->direction;
            step.packet = packet->packet;
        }

        if (++script.sends > maximum_sends) {
            return unexpected("Script exceeds 64 sends.");
        }

        script.duration_ms += SCRIPT_SEND_SPACING_MS;

        return {};
    }

    ExperimentScript script;
    bool protocol_declared = false;
    bool budget_declared = false;
    std::map<string, PacketTemplate> templates;
    std::set<string> captured_templates;
    size_t template_bytes = 0;
    ExperimentVariables variables;
    ExperimentInputs inputs;
    size_t calls = 0;
    bool has_packet_inputs = false;
    bool matched_packet = false;
    vector<Branch> branches;
    vector<Loop> loops;
    size_t execution_weight = 1;
    size_t executed_steps = 0;
};

}

expected<ExperimentScript, string> parse_experiment_script(string_view text) {
    if (text.size() > MAXIMUM_PROGRAM_BYTES) {
        return unexpected("Program exceeds 256 KiB.");
    }

    const auto expanded = expand_experiment_repeats(text);

    if (!expanded) {
        return unexpected(expanded.error());
    }

    if (text.size() > MAXIMUM_SCRIPT_BYTES && std::ranges::none_of(*expanded, [](const auto& line) {
            return line.text.starts_with("javascript ") || line.text.starts_with("javascript\t");
        })) {
        return unexpected("Scripts without JavaScript calls support up to 64 KiB.");
    }

    ScriptParser parser;
    return parser.parse(*expanded);
}

bool experiment_requires_session(const ExperimentScript& script) {
    if (!script.event_input.empty()) {
        return true;
    }

    for (const auto& [line, observation] : script.observations) {
        if (experiment_input_requires_live_state(observation.second)) {
            return true;
        }
    }

    for (const auto& step : script.steps) {
        if (step.input && experiment_input_requires_live_state(*step.input)) {
            return true;
        }

        if (step.javascript && std::ranges::any_of(step.javascript->inputs, [](const auto& port) {
                return experiment_input_requires_live_state(port.second.expression);
            })) {
            return true;
        }

        switch (step.action) {
            case ExperimentAction::Packet:
            case ExperimentAction::Set:
            case ExperimentAction::SetValue:
            case ExperimentAction::Let:
            case ExperimentAction::If:
            case ExperimentAction::Else:
            case ExperimentAction::Wait:
            case ExperimentAction::JavaScript:
            case ExperimentAction::Store:
            case ExperimentAction::ForEach:
            case ExperimentAction::EndForEach:
            case ExperimentAction::While:
            case ExperimentAction::EndWhile:
                break;
            default:
                return true;
        }
    }

    return false;
}

bool experiment_inputs_require_session(const ExperimentInputs& inputs) {
    return std::any_of(inputs.begin(), inputs.end(), [](const auto& item) { return experiment_entity_reference(item.second); });
}

std::expected<void, std::string> validate_experiment_inputs(const ExperimentScript& script, const ExperimentInputs& inputs) {
    if (inputs.size() != script.input_types.size()) {
        return std::unexpected("Bind each declared Script input before running; undeclared inputs are not accepted.");
    }

    std::size_t bytes = 0;

    try {
        for (const auto& [name, type] : script.input_types) {
            const auto value = inputs.find(name);

            if (value == inputs.end() || !experiment_input_matches(value->second, type)) {
                return std::unexpected("Script input is missing or has the wrong type: " + name);
            }

            if (value->second.is_object() &&
                value->second.value("kind", nlohmann::json{}) == "entity_reference" &&
                !experiment_entity_reference(value->second)) {
                return std::unexpected("Malformed live entity input: " + name);
            }

            const auto checked = validate_experiment_native_value(value->second);

            if (!checked) {
                return std::unexpected(checked.error() + " Input: " + name);
            }

            const auto size = name.size() + value->second.dump().size();

            if (size > MAXIMUM_SCRIPT_INPUT_BYTES - bytes) {
                return std::unexpected("Script inputs exceed the shared 1 MiB value budget.");
            }

            bytes += size;
        }
    } catch (const nlohmann::json::exception&) {
        return std::unexpected("Script input contains invalid text or unsupported values.");
    }

    return {};
}

expected<ExperimentScript, string> load_experiment_script(const std::filesystem::path& path) {
    const auto text = read_bounded_file(path, MAXIMUM_PROGRAM_BYTES);
    return text ? parse_experiment_script(*text) : unexpected(text.error());
}

}
