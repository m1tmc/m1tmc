// SPDX-License-Identifier: MPL-2.0

#include "control/Program.hpp"
#include "control/MinecraftInterface.hpp"

#include "control/ProgramFlow.hpp"
#include "control/ProgramExpression.hpp"
#include "control/ProgramValue.hpp"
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
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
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

bool webhook_expression_allowed(const json& expression) {
    if (expression.contains("fields")) {
        return std::ranges::all_of(expression.at("fields"), webhook_expression_allowed);
    }

    if (expression.contains("object") || expression.contains("literal") || expression.contains("bytes")) {
        return true;
    }

    const auto* selection = &expression;
    string path;

    while (selection->contains("input") && (selection->contains("get") || selection->contains("access"))) {
        if (selection->contains("get")) {
            const auto type = selection->value("type", "");

            if (selection->at("input").contains("packet") && type != "string" && type != "number" && type != "boolean") {
                return false;
            }

            path = selection->at("get").get<string>() + path;
        } else if (selection->at("access").is_string()) {
            path = "/" + selection->at("access").get<string>() + path;
        } else {
            break;
        }

        selection = &selection->at("input");
    }

    if (selection->contains("packet")) {
        static const std::set<string> metadata{
            "/candidates",
            "/decodeStatus",
            "/direction",
            "/elapsedUs",
            "/id",
            "/intervalMs",
            "/lost",
            "/name",
            "/payloadSize",
            "/protocolVersion",
            "/sequence",
            "/sessionId",
            "/state",
            "/status",
            "/tick",
            "/timestampUnixUs"
        };

        if (path.starts_with("/packet/")) {
            path.erase(0, 7);
        }

        if (metadata.contains(path)) {
            return true;
        }

        const auto prefix = path.find('/', 1);

        if (prefix == string::npos || prefix + 1 == path.size()) {
            return false;
        }

        const auto section = path.substr(0, prefix);

        if (section != "/fields" && section != "/exactFields" && section != "/entity") {
            return false;
        }

        std::ranges::transform(path, path.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

        for (const auto* key : {"password", "token", "secret", "signature", "payload", "encrypt", "certificate"}) {
            if (path.contains(key)) {
                return false;
            }
        }

        return true;
    }

    return expression.is_primitive() || std::ranges::all_of(expression, webhook_expression_allowed);
}

namespace {

void collect_references(const json& expression, std::set<string>& references) {
    if (expression.is_primitive() || expression.contains("literal") || expression.contains("object") || expression.contains("bytes")) {
        return;
    }

    for (const auto* key : {"state", "iteration"}) {
        if (expression.contains(key) && expression.at(key).is_string()) {
            references.insert(expression.at(key).get<string>());
        }
    }

    for (const auto& child : expression) {
        collect_references(child, references);
    }
}

expected<void, string> validate_webhook_values(const vector<ProgramStep>& steps) {
    std::map<string, std::set<string>> dependents;
    std::set<string> restricted;
    vector<string> pending;

    for (const auto& step : steps) {
        if (!step.input || (step.action != ProgramAction::Store &&
            step.action != ProgramAction::ForEach &&
            step.action != ProgramAction::Temporal)) {
            continue;
        }

        if (!webhook_expression_allowed(*step.input)) {
            pending.push_back(step.name);
        }

        std::set<string> references;
        collect_references(*step.input, references);

        for (const auto& name : references) {
            dependents[name].insert(step.name);
        }
    }

    while (!pending.empty()) {
        auto name = std::move(pending.back());
        pending.pop_back();

        if (restricted.insert(name).second) {
            const auto& targets = dependents[name];
            pending.insert(pending.end(), targets.begin(), targets.end());
        }
    }

    for (const auto& step : steps) {
        if (step.action != ProgramAction::Webhook) {
            continue;
        }

        std::set<string> references;
        collect_references(*step.input, references);

        if (!webhook_expression_allowed(*step.input) || std::ranges::any_of(references, [&](const auto& name) { return restricted.contains(name); })) {
            return unexpected("Line " + to_string(step.line) + ": Select individual nonsensitive packet fields for a webhook.");
        }
    }

    return {};
}

constexpr size_t maximum_templates = 32;
constexpr size_t maximum_variables = 32;
constexpr size_t maximum_repeat_count = 16;
constexpr size_t maximum_sends = 64;
constexpr uint64_t maximum_duration_ms = 60000;

struct PacketTemplate {
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
};

bool valid_template_name(string_view name) {
    return program_name(name) && name != "c2s" && name != "s2c";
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
    size_t current_line = 0;

    expected<Program, string> parse(const vector<ProgramSourceLine>& lines) {
        size_t statements = 0;
        size_t duration_limit_line = 0;

        for (const auto& source : lines) {
            current_line = source.number;
            const string& line = source.text;
            const auto split = line.find_first_of(" \t");
            auto action = line.substr(0, split);
            string argument;

            if (split != string::npos) {
                argument = line.substr(split + 1);
            }

            const bool assignment = argument.starts_with('=') && !argument.starts_with("==");

            if (assignment) {
                action.clear();
            }

            if (action == "on" || action == "every") {
                if (script.handlers.empty() && script.steps.size() != states) {
                    throw std::invalid_argument("Put only declarations before event handlers.");
                }

                start_handler(action, argument);
                duration_limit_line = 0;
                continue;
            }

            if (action == "endhandler") {
                end_handler();
                continue;
            }

            if (!handler && !script.handlers.empty()) {
                throw std::invalid_argument("Put commands inside an event handler.");
            }

            if (handler && (action == "protocol" || action == "input" || action == "budget" || action == "replace-next" || action == "intercept")) {
                throw std::invalid_argument("Headers and interception rules cannot occur inside a handler.");
            }

            if (action == "state" && (handler || function || !scopes.empty() || script.steps.size() != states)) {
                throw std::invalid_argument("Declare shared state before event handlers.");
            }

            if (action == "dataset") {
                if (handler || function || !script.steps.empty() || script.datasets.size() >= 8) {
                    throw std::invalid_argument("Declare up to eight datasets before the program body.");
                }

                ProgramExpression parser(argument, bindings, script.functions);
                const auto name = parser.name();
                DatasetDefinition definition;

                if (parser.take("table")) {
                    definition.table = parser.quoted();
                } else {
                    parser.require("observations");
                }

                parser.require("(");
                do {
                    DatasetColumn column;
                    column.name = parser.quoted();
                    parser.require(":");
                    column.type = parser.name();
                    column.optional = parser.take("optional");
                    definition.columns.push_back(std::move(column));
                } while (parser.take(","));
                parser.require(")");
                parser.finish();
                validate_dataset(definition);

                if (!script.datasets.emplace(name, std::move(definition)).second) {
                    parser.error("Dataset already declared.");
                }

                continue;
            }

            if (action == "function") {
                start_function(argument);
                continue;
            }

            if (action == "endfunction") {
                end_function();
                duration_limit_line = 0;
                continue;
            }

            if (function && (action == "intercept" || action == "input" || action == "protocol" || action == "budget")) {
                throw std::invalid_argument("Use native statements inside a function. Headers and inline rules belong outside functions.");
            }

            if (action == "protocol") {
                if (statements || protocol_declared) {
                    return unexpected("Line " + to_string(source.number) + ": Protocol must be declared once, before all commands.");
                }

                istringstream fields(argument);
                string version;
                string extra;

                if (!(fields >> version) || (fields >> extra)) {
                    return unexpected("Line " + to_string(source.number) + ": Use protocol <number> or protocol any.");
                }

                if (version == "any") {
                    script.protocol_version = 0;
                    protocol_declared = true;
                    continue;
                }

                const auto parsed = std::from_chars(version.data(), version.data() + version.size(), script.protocol_version);

                if (parsed.ec != std::errc{} ||
                    parsed.ptr != version.data() + version.size() ||
                    !is_supported_interception_protocol(script.protocol_version)) {
                    return unexpected("Line " + to_string(source.number) + ": Choose a supported protocol number or any for portable observations.");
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

                const auto placeholder = program_input_placeholder(type);

                if (statements ||
                    !program_name(name) ||
                    !placeholder ||
                    inputs.contains(name) ||
                    inputs.size() >= maximum_variables) {
                    return unexpected("input requires a unique name and native type before commands; declare inputs before state and handlers.");
                }

                if (tokens >> extra) {
                    string literal;
                    std::getline(tokens, literal);
                    if (extra != "=") {
                        return unexpected("Use = followed by one JSON default for input " + name + ".");
                    }

                    auto value = parse_program_default(type, literal);
                    if (!value) {
                        return unexpected("Input " + name + ". " + value.error());
                    }
                    script.input_defaults.emplace(name, std::move(*value));
                }

                script.input_types.emplace(name, type);

                inputs.emplace(name, *placeholder);
                bindings[name] = {{"input", name}};
                bindings["type:" + name] = type;
                continue;
            }

            if (action == "show" && ++shows > 32) {
                return unexpected("Line " + to_string(source.number) + ": At most 32 observations are supported.");
            }

            if (++statements > MAXIMUM_SCRIPT_STATEMENTS) {
                return unexpected("Line " + to_string(source.number) + ": Script exceeds 256 statements.");
            }

            ProgramStep step;
            step.line = source.number;

            const auto weight = execution_weight;
            const auto sends_before = script.sends;
            const auto duration_before = script.duration_ms;

            if (action == "else" || action == "endif" || action == "endfor" || action == "endwhile" || action == "endrepeat") {
                leave_scope();

                if (action == "else") {
                    enter_scope();
                }
            }

            expected<void, string> parsed;

            if (action == "for" || action == "while" || action == "repeat") {
                enter_scope();
                parsed = begin_loop(step, action, argument);
            } else {
                parsed = parse_command(step, action, assignment ? line : argument);
            }

            if (step.action == ProgramAction::If) {
                enter_scope();
            }

            if (!parsed) {
                return unexpected("Line " + to_string(source.number) + ": " + parsed.error());
            }

            if (action == "endif") {
                continue;
            }

            validate_context(step);

            const auto visits = step.action == ProgramAction::While ? weight * (step.maximum_items + 1) : weight;
            executed_steps += visits;
            script.sends += (script.sends - sends_before) * (visits - 1);
            script.duration_ms += (script.duration_ms - duration_before) * (visits - 1);

            const auto duration = script.duration_ms - duration_before_handler;
            if (duration >= maximum_duration_ms && !duration_limit_line) {
                duration_limit_line = source.number;
            }

            if ((handler || function) && duration > maximum_duration_ms) {
                throw std::invalid_argument("Scheduled waits, calls and send spacing exceed 60 seconds per invocation.");
            }

            if (executed_steps > script.execution_budget) {
                return unexpected("Line " + to_string(source.number) + ": Loop bounds require " + to_string(executed_steps) + " executed steps; configured budget is " + to_string(script.execution_budget) + ".");
            }

            if (script.sends - sends_before_handler > maximum_sends) {
                return unexpected("Line " + to_string(source.number) + ": Loop bounds exceed 64 sends/replacements.");
            }

            script.steps.push_back(std::move(step));
        }

        std::erase_if(script.functions, [&](const auto& entry) { return !used_functions.contains(entry.first); });
        std::erase_if(script.webhooks, [&](const auto& entry) { return !used_webhooks.contains(entry.first); });
        std::erase_if(script.temporal, [&](const auto& entry) { return !used_temporal.contains(entry.first); });

        if (states && script.handlers.empty()) {
            throw std::invalid_argument("Shared state requires an event handler.");
        }

        if (!script.handlers.empty()) {
            if (script.handlers.front().state != ProtocolState::Play && find_program_step(script, [](const auto& step) {
                    return step.action == ProgramAction::Packet ||
                        step.action == ProgramAction::Send ||
                        step.action == ProgramAction::Await ||
                        step.action == ProgramAction::NetworkDelay ||
                        step.action == ProgramAction::Minecraft ||
                        program_step_reads_live_state(step);
                })) {
                throw std::invalid_argument("Minecraft interface changes, live entity reads, packet templates, sends, packet waits and network delay require Play.");
            }

            if (find_program_step(script, [](const auto& step) { return step.action == ProgramAction::Replace; })) {
                throw std::invalid_argument("Interception rules cannot run inside event programs.");
            }

            return std::move(script);
        }

        const bool inline_interception = std::any_of(script.steps.begin(), script.steps.end(), [](const auto& step) {
            return step.action == ProgramAction::Replace && step.input.has_value();
        });

        if (inline_interception && (!script.datasets.empty() || !script.webhooks.empty() || !script.temporal.empty())) {
            return unexpected("Inline interception cannot use datasets, temporal operations or webhooks.");
        }

        if (!script.input_types.empty() && inline_interception) {
            return unexpected("External Script inputs cannot be retained by an interception rule.");
        }

        if (inline_interception && script.steps.size() != 1) {
            return unexpected("Inline interception must be the only script operation.");
        }

        if (script.duration_ms > maximum_duration_ms) {
            return unexpected("Line " + to_string(duration_limit_line) + ": Scheduled waits, calls and send spacing exceed 60 seconds.");
        }

        const bool has_inputs = !script.input_types.empty();
        const bool has_operations = script.sends || find_program_step(script, [](const auto& step) {
            return step.action == ProgramAction::Show ||
                step.action == ProgramAction::Call ||
                step.action == ProgramAction::NetworkDelay ||
                (step.action == ProgramAction::Await && !step.name.empty());
        });

        if (script.datasets.empty() && script.webhooks.empty() && script.temporal.empty() &&
            (script.steps.empty() || (!has_operations && !has_inputs))) {
            return unexpected("Add an executable operation such as show or send.");
        }

        return std::move(script);
    }

private:
    struct Scope {
        ExpressionBindings before;
        vector<size_t> locals;
    };

    struct FunctionUse {
        size_t sends = 0;
        uint64_t duration_ms = 0;
        size_t depth = 1;
        std::set<string> dependencies;
    };

    std::map<string, FunctionUse> usage;
    FunctionUse body;
    std::set<string> used_functions;
    std::set<string> used_webhooks;
    std::set<string> used_temporal;
    bool selecting_event = false;

    void validate_context(const ProgramStep& step) {
        const auto action = step.action;
        const bool calculation = program_calculation(action);

        if (selecting_event && !calculation) {
            throw std::invalid_argument("Event targets and filters can call only side-effect-free functions.");
        }

        if (function) {
            return;
        }

        if (action == ProgramAction::Insert && !script.datasets.at(step.name).table &&
            (!handler || (handler->kind != ProgramEventKind::Packet && !handler->snapshot))) {
            throw std::invalid_argument("Observation datasets require a packet or position snapshot handler.");
        }

        if (action == ProgramAction::Webhook) {
            used_webhooks.insert(step.name);
        }

        if (action == ProgramAction::Temporal) {
            if (script.temporal.at(step.expression).operation == "region" && (!handler || !handler->snapshot)) {
                throw std::invalid_argument("Use membership in an entity position snapshot handler.");
            }

            used_temporal.insert(step.expression);
        }
    }

    void include_function(const string& name) {
        const auto& use = usage.at(name);

        if (function) {
            body.depth = std::max(body.depth, use.depth + 1);

            if (body.depth > MAXIMUM_SCRIPT_CALL_DEPTH) {
                throw std::invalid_argument("Function calls exceed eight levels.");
            }

            body.dependencies.insert(name);
            body.dependencies.insert(use.dependencies.begin(), use.dependencies.end());
        } else {
            const auto include = [&](const string& dependency) {
                used_functions.insert(dependency);

                for (const auto& step : script.functions.at(dependency).steps) {
                    validate_context(step);
                }
            };

            include(name);

            for (const auto& dependency : use.dependencies) {
                include(dependency);
            }
        }

        script.sends += use.sends;
        script.duration_ms += use.duration_ms;
    }

    expected<json, string> check(const json& expression, bool allow_functions = true) {
        return evaluate_program_input(expression, inputs, true, {}, {}, [&](const string& name, json arguments) -> expected<json, string> {
            if (!allow_functions) {
                return unexpected("Packet predicates accept expressions and pure built-in operations only.");
            }

            const auto found = script.functions.find(name);

            if (found == script.functions.end() || arguments.size() != found->second.parameters.size()) {
                return unexpected("Invalid call to " + name + ".");
            }

            size_t index = 0;

            for (const auto& [parameter, type] : found->second.parameters) {
                const auto& argument = arguments[index++];

                if (!argument.is_null() && !program_input_matches(argument, type)) {
                    return unexpected(name + " expects " + type + " for " + parameter + ".");
                }
            }

            include_function(name);

            if (found->second.result.empty()) {
                return json{};
            }

            return program_input_placeholder(found->second.result);
        });
    }

    string check_expression(const json& expression, const string& type = {}, bool allow_functions = true) {
        const auto value = check(expression, allow_functions);

        if (!value) {
            throw std::invalid_argument(value.error());
        }

        const auto known = ProgramExpression({}, bindings, script.functions).known_type(expression);
        const auto actual = known.empty() ? program_input_type(*value) : known;

        if (!type.empty()) {
            if ((!known.empty() && known != "auto" && type != known) ||
                (!value->is_null() && !program_input_matches(*value, type))) {
                throw std::invalid_argument("Expected " + type + " but received " + actual + ".");
            }

            return type;
        }

        if (actual.empty() || (actual == "auto" && value->is_null())) {
            return "auto";
        }

        return actual == "auto" ? program_input_type(*value) : actual;
    }

    json expression(string_view text, const string& expected_type) {
        ProgramExpression parser(text, bindings, script.functions);
        auto result = parser.expression();
        parser.finish();
        check_expression(result, expected_type);
        return result;
    }

    std::pair<string, json> observation(string_view text) {
        ProgramExpression parser(text, bindings, script.functions);
        auto value = parser.expression();
        const auto type = check_expression(value, parser.take("as") ? parser.type() : string{});
        parser.finish();

        return {type, std::move(value)};
    }

    void start_handler(const string& action, const string& argument) {
        handler = &script.handlers.emplace_back();
        handler->line = current_line;
        handler->begin = script.steps.size();
        string options = argument;

        if (action == "on") {
            istringstream stream(argument);
            string kind;
            stream >> kind;

            if (kind == "region") {
                json value;
                stream >> value;
                const auto region = parse_program_region(value);

                if (!region) {
                    throw std::invalid_argument(region.error());
                }

                handler->kind = ProgramEventKind::Region;
                handler->region = *region;
            } else if (kind == "entity") {
                handler->kind = ProgramEventKind::Entity;
            } else if (kind == "menu_click") {
                handler->kind = ProgramEventKind::MenuClick;
            } else if (kind != "packet") {
                throw std::invalid_argument("Expected on packet, on region, on entity or on menu_click.");
            }

            options.clear();
            std::getline(stream >> std::ws, options);
        }

        ProgramExpression parser(options, bindings, script.functions);

        if (action == "every") {
            handler->kind = ProgramEventKind::Timer;
            handler->interval_ms = parser.duration();
            if (parser.take("menu")) {
                handler->menu = parser.quoted();
                if (!menu_key(handler->menu)) {
                    parser.error("Use 1 to 64 letters, digits, underscores or hyphens for the menu ID.");
                }
            }
        } else if (handler->kind == ProgramEventKind::Packet) {
            if (parser.take("clientbound") || parser.take("s2c")) {
                handler->direction = PacketDirection::ServerToClient;
            } else if (parser.take("serverbound") || parser.take("c2s")) {
                handler->direction = PacketDirection::ClientToServer;
            } else {
                parser.require("any");
            }

            if (parser.take("id")) {
                const auto id = parser.count();

                if (id > 2147483647) {
                    parser.error("Invalid packet ID.");
                }

                handler->identifier = static_cast<std::int32_t>(id);
            }

            if (parser.take("in")) {
                if (parser.take("handshake")) {
                    handler->state = ProtocolState::Handshake;
                } else if (parser.take("status")) {
                    handler->state = ProtocolState::Status;
                } else if (parser.take("login")) {
                    handler->state = ProtocolState::Login;
                } else if (parser.take("configuration")) {
                    handler->state = ProtocolState::Configuration;
                } else {
                    parser.require("play");
                }
            }

            if (parser.take("field")) {
                handler->field = parser.quoted();

                if (!field_assignment(handler->field) || handler->field.size() > 512 || handler->field.find_first_of("\r\n") != string::npos) {
                    parser.error("Expected a single field condition path=value up to 512 bytes.");
                }
            }
        } else if (handler->kind == ProgramEventKind::Entity) {
            parser.require("position");
            handler->snapshot = parser.take("snapshot");
        }

        if (handler->state != script.handlers.front().state) {
            parser.error("A subscription is bound to one protocol state. Use separate programs for different states.");
        }

        selecting_event = true;

        if (!handler->snapshot && (handler->kind == ProgramEventKind::Entity || (handler->region && !handler->region->block_event())) && parser.take("target")) {
            handler->target = parser.expression();
            const auto type = check_expression(*handler->target);

            if (type != "object" && type != "number" && type != "auto") {
                parser.error("Target an entity ID, reference or selector.");
            }
        }

        if (parser.take("as")) {
            handler->name = parser.name();
        }

        if (bindings.contains(handler->name) || inputs.size() >= maximum_variables) {
            parser.error("Give the event a unique name within the 32-binding limit.");
        }

        saved_inputs = inputs;
        global_bindings = bindings;
        bindings[handler->name] = {{"packet", handler->name}};
        inputs.emplace(handler->name, json::object());

        if (parser.take("policy")) {
            if (parser.take("skip")) {
                handler->policy = ProgramScheduling::Skip;
            } else if (parser.take("latest")) {
                handler->policy = ProgramScheduling::Latest;
            } else {
                parser.require("queue");
            }
        }

        if (parser.take("limit")) {
            handler->limit = parser.count();

            if (!handler->limit) {
                parser.error("The invocation limit must be positive.");
            }
        }

        if (parser.take("cooldown")) {
            handler->cooldown_ms = parser.duration();
        }

        if (parser.take("when")) {
            handler->filter = parser.expression();
            check_expression(*handler->filter, "boolean");

            if (handler->state != ProtocolState::Play && program_input_requires_live_state(*handler->filter)) {
                parser.error("Live entity reads require Play.");
            }
        }

        parser.finish();
        selecting_event = false;
        executed_steps = 0;
        duration_before_handler = script.duration_ms;
        sends_before_handler = script.sends;
    }

    void end_handler() {
        handler->end = script.steps.size();

        if (handler->begin == handler->end) {
            throw std::invalid_argument("An event handler needs a body.");
        }

        handler = nullptr;
        bindings = std::move(global_bindings);
        inputs = std::move(saved_inputs);
        templates.clear();
        captured_templates.clear();
        template_bytes = 0;
        matched_packet = false;
    }

    void enter_scope() {
        scopes.push_back({bindings, {}});
    }

    void leave_scope() {
        auto scope = std::move(scopes.back());
        scopes.pop_back();
        bindings = std::move(scope.before);

        for (const auto index : scope.locals) {
            auto& local = script.steps[index];
            local.scope_end = script.steps.size();
            inputs.erase(local.action == ProgramAction::Await ? local.name : "state:" + local.name);
        }
    }

    void start_function(const string& argument) {
        if (function || !script.steps.empty() || !scopes.empty()) {
            throw std::invalid_argument("Declare functions before executable commands.");
        }

        ProgramExpression parser(argument, bindings, script.functions);
        function = parser.signature();
        body = {};
        global_bindings = std::move(bindings);
        bindings.clear();
        enter_scope();
        saved_inputs = std::move(inputs);
        inputs.clear();

        for (const auto& [name, type] : function->parameters) {
            inputs["state:" + name] = {{"type", type}, {"value", *program_input_placeholder(type)}};
            bindings[name] = {{"state", name}, {"type", type}};
        }
    }

    void end_function() {
        vector<bool> returns(script.steps.size() + 1, false);

        for (size_t i = script.steps.size(); i-- > 0;) {
            const auto& step = script.steps[i];

            if (step.action == ProgramAction::Return) {
                returns[i] = true;
            } else if (step.action == ProgramAction::Else) {
                returns[i] = returns[step.jump];
            } else if (step.action == ProgramAction::If) {
                returns[i] = returns[i + 1] && returns[step.jump];
            } else if (step.action == ProgramAction::While || step.action == ProgramAction::ForEach) {
                returns[i] = returns[step.jump];
            } else if (step.action == ProgramAction::Break || step.action == ProgramAction::Continue) {
                returns[i] = returns[script.steps[step.jump].jump];
            } else {
                returns[i] = returns[i + 1];
            }
        }

        if (!function->result.empty() && !returns.front()) {
            throw std::invalid_argument("Function " + function->name + " must return a value on every path.");
        }

        leave_scope();
        bindings = std::move(global_bindings);
        inputs = std::move(saved_inputs);
        function->steps.swap(script.steps);
        const auto name = function->name;
        script.functions.emplace(name, std::move(*function));
        body.sends = std::exchange(script.sends, 0);
        body.duration_ms = std::exchange(script.duration_ms, 0);
        usage.emplace(name, std::move(body));
        function.reset();
        executed_steps = 0;
        templates.clear();
        captured_templates.clear();
        template_bytes = 0;
        matched_packet = false;
    }

    bool can_declare(const string& name) const {
        if (!bindings.contains(name)) {
            return true;
        }

        return !scopes.empty() && scopes.back().before.contains(name) && bindings.at(name) == scopes.back().before.at(name);
    }

    void declare_variable(ProgramStep& step, const string& name, const string& type) {
        if (!can_declare(name)) {
            throw std::invalid_argument("Variable already declared: " + name);
        }

        if (inputs.size() >= maximum_variables) {
            throw std::invalid_argument("Script exceeds 32 active input and state bindings.");
        }

        step.field = type;
        step.name = name;

        if (!scopes.empty()) {
            scopes.back().locals.push_back(script.steps.size());
            step.name = "@" + to_string(script.steps.size());
        }

        const auto placeholder = type == "auto" ? json(nullptr) : *program_input_placeholder(type);
        inputs["state:" + step.name] = {{"type", type}, {"value", placeholder}};
        bindings[name] = {{"state", step.name}, {"type", type}};
    }

    void assign(ProgramStep& step, string_view text, bool declaration) {
        ProgramExpression parser(text, bindings, script.functions);
        const auto name = parser.name();
        const auto type = declaration && parser.take(":") ? parser.type() : string{};
        parser.require("=");
        step.action = ProgramAction::Store;
        step.input = parser.expression();
        parser.finish();

        if (declaration) {
            declare_variable(step, name, check_expression(*step.input, type));
            return;
        }

        const auto existing = bindings.find(name);

        if (existing == bindings.end()) {
            parser.error("Unknown variable " + name + ". Declare it with let.");
        }

        const auto& binding = existing->second;

        if (!binding.contains("state")) {
            parser.error("Cannot assign to an input or iteration binding.");
        }

        step.name = binding.at("state").get<string>();
        step.field = binding.at("type").get<string>();
        check_expression(*step.input, step.field == "auto" ? string{} : step.field);
    }

    expected<void, string> begin_loop(ProgramStep& step, string_view action, const string& argument) {
        ProgramExpression parser(argument, bindings, script.functions);
        const bool conditional = action == "while";
        size_t maximum = MAXIMUM_SCRIPT_LOOP_ITEMS;

        if (action == "repeat") {
            step.action = ProgramAction::Repeat;
            step.maximum_items = parser.count();
            maximum = maximum_repeat_count;
        } else {
            if (conditional) {
                step.action = ProgramAction::While;
                maximum = MAXIMUM_SCRIPT_EXECUTION_BUDGET;
            } else {
                step.action = ProgramAction::ForEach;
                parser.require("each");
                step.name = parser.name();
                step.field = parser.take(":") ? parser.type() : "auto";
                parser.require("in");
            }

            step.input = parser.expression();
            step.maximum_items = parser.take("limit") ? parser.count() : DEFAULT_SCRIPT_LOOP_ITEMS;
            check_expression(*step.input, conditional ? "boolean" : "list");
        }

        parser.finish();

        if (!step.maximum_items || step.maximum_items > maximum) {
            return unexpected("Loop limit must be between 1 and " + to_string(maximum) + ".");
        }

        if (step.action == ProgramAction::ForEach) {
            const auto name = step.name;

            if (inputs.contains("loop:" + name)) {
                step.name = "@" + to_string(script.steps.size());
            }

            if (inputs.contains("loop:" + step.name) || inputs.size() >= maximum_variables) {
                return unexpected("Choose a distinct iteration name within the active binding limit.");
            }

            const auto item = step.field == "auto" ? json(nullptr) : *program_input_placeholder(step.field);
            inputs["loop:" + step.name] = {{"type", step.field}, {"item", item}, {"index", 0}};
            bindings[name] = {{"iteration", step.name}, {"output", "item"}, {"type", step.field}};
        }

        if (execution_weight > script.execution_budget / step.maximum_items) {
            return unexpected("Nested loops exceed the configured execution budget.");
        }

        loops.push_back({script.steps.size(), execution_weight, step.name});
        execution_weight *= step.maximum_items;
        return {};
    }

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

    void end_loop(ProgramStep& step) {
        const auto loop = loops.back();
        script.steps[loop.start].jump = script.steps.size() + 1;

        const bool conditional = script.steps[loop.start].action == ProgramAction::While;

        step.action = conditional ? ProgramAction::EndWhile : ProgramAction::EndForEach;
        step.jump = loop.start + (conditional ? 0 : 1);

        if (!loop.name.empty()) {
            inputs.erase("loop:" + loop.name);
        }

        execution_weight = loop.weight;
        matched_packet = false;
        loops.pop_back();
    }

    expected<void, string> parse_command(ProgramStep& step, string_view action, const string& argument) {
        if (action == "insert" || action == "webhook") {
            ProgramExpression parser(argument, bindings, script.functions);

            if (action == "insert") {
                step.action = ProgramAction::Insert;
                step.name = parser.name();

                if (!script.datasets.contains(step.name)) {
                    parser.error("Declare this dataset before use.");
                }

                step.input = parser.expression();
                check_expression(*step.input, "object");

                if (step.input->contains("fields") || step.input->contains("object")) {
                    const auto& fields = step.input->at(step.input->contains("fields") ? "fields" : "object");
                    const auto& columns = script.datasets.at(step.name).columns;

                    for (const auto& field : fields.items()) {
                        const auto found = std::ranges::find_if(columns, [&](const auto& column) {
                            return column.name == field.key();
                        });

                        if (found == columns.end()) {
                            parser.error("Undeclared column " + field.key() + ".");
                        }
                    }
                }
            } else {
                step.action = ProgramAction::Webhook;
                step.name = parser.quoted();
                const auto kind = parser.name();

                if (step.name.empty() || step.name.size() > 64 || step.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_- .") != string::npos ||
                    (kind != "http" && kind != "discord")) {
                    parser.error("Use a logical destination name and http or discord.");
                }

                const auto type = kind == "http" ? WebhookKind::Http : WebhookKind::Discord;
                const auto [found, inserted] = script.webhooks.emplace(step.name, type);

                if (script.webhooks.size() > 8 || found->second != type) {
                    parser.error("Use up to eight destinations with one kind each.");
                }

                step.input = parser.expression();
                check_expression(*step.input, kind == "http" ? "object" : "string");
            }

            if (parser.take("where")) {
                step.filter = parser.expression();
                check_expression(*step.filter, "boolean");
            }

            step.tolerate_missing = parser.take("skip_invalid");
            parser.finish();
            return {};
        }

        if (action == "query") {
            ProgramExpression parser(argument, bindings, script.functions);
            const auto result = parser.name();
            parser.require("from");
            const auto name = parser.name();
            step.newest_first = parser.take("latest");
            parser.require("limit");
            const auto count = parser.count();
            parser.finish();

            if (!script.datasets.contains(name) || !count || count > 200) {
                parser.error("Choose a declared dataset and a limit of 1 to 200 rows.");
            }

            if (step.newest_first && !script.datasets.at(name).row_id()) {
                parser.error("To read the latest rows, rename one of the rowid, _rowid_ or oid columns.");
            }

            declare_variable(step, result, "list");
            step.action = ProgramAction::Query;
            step.expression = name;
            step.maximum_items = count;
            return {};
        }

        if (action == "history" || action == "window" || action == "membership") {
            ProgramExpression parser(argument, bindings, script.functions);
            const auto name = parser.name();
            TemporalDefinition definition;
            definition.operation = action == "membership" ? "region" : string(action);
            json arguments = json::object();

            if (action == "membership") {
                definition.type = "boolean";
                parser.require("in");
                const auto literal = parser.expression();
                const auto region = parse_program_region(literal.value("object", json{}));

                if (!region || region->block_event() || region->local_player) {
                    parser.error("Use a position region with localPlayer set to false.");
                }

                arguments["region"] = program_region_value(*region);
            } else {
                if (action == "window") {
                    definition.type = "number";
                    definition.window_ms = parser.duration();
                } else {
                    definition.type = parser.type();
                }

                parser.require("value");
                arguments["value"] = parser.expression();
                check_expression(arguments.at("value"), definition.type);

                if (action == "window" && parser.take("match")) {
                    arguments["match"] = parser.expression();
                    check_expression(arguments.at("match"), "boolean");
                }

                if (parser.take("key")) {
                    arguments["key"] = parser.expression();
                    check_expression(arguments.at("key"), "string");
                }

                if (parser.take("keys")) {
                    definition.maximum_keys = parser.count();
                }

                if (parser.take("expires")) {
                    definition.expires_ms = parser.duration();
                }

                if (action == "window" && parser.take("samples")) {
                    definition.maximum_samples = parser.count();
                }
            }

            parser.finish();
            validate_temporal_definition(definition);
            const auto [found, inserted] = script.temporal.emplace(name, definition);

            if (script.temporal.size() > 16 || found->second != definition) {
                parser.error("Use up to 16 temporal names with consistent settings across handlers.");
            }

            declare_variable(step, name, "object");
            step.action = ProgramAction::Temporal;
            step.expression = name;
            step.input = std::move(arguments);
            return {};
        }

        if (action.empty()) {
            assign(step, argument, false);
            return {};
        }

        if (action == "state" || action == "let") {
            assign(step, argument, true);

            if (action == "state") {
                ++states;
            }
            return {};
        }

        if (action == "call") {
            ProgramExpression parser(argument, bindings, script.functions);
            step.action = ProgramAction::Call;
            step.input = parser.statement_call();

            if (const auto valid = check(*step.input); !valid) {
                return unexpected(valid.error());
            }

            return {};
        }

        if (action == "return") {
            if (!function) {
                return unexpected("return requires a function.");
            }

            step.action = ProgramAction::Return;

            if (function->result.empty() != argument.empty()) {
                return unexpected(function->result.empty() ? "Use return without a value in this function." : "Return a value of type " + function->result + ".");
            }

            if (!argument.empty()) {
                step.input = expression(argument, function->result);
            }

            return {};
        }

        if (action == "minecraft") {
            std::istringstream tokens(argument);
            tokens >> step.name;
            if (std::ranges::find(minecraft_operations, step.name) == std::end(minecraft_operations)) {
                return unexpected("Choose a Minecraft display, inventory menu, world visual, sound, particle, weather or time operation.");
            }

            step.action = ProgramAction::Minecraft;
            std::string options;
            std::getline(tokens >> std::ws, options);
            if (step.name.starts_with("clear_") || step.name.starts_with("restore_") || step.name == "remove_sidebar") {
                if (!options.empty()) {
                    return unexpected("This Minecraft operation takes no options.");
                }
            } else {
                step.input = expression(options, "object");
                if (step.input->contains("object")) {
                    if (auto valid = validate_minecraft_options(step.name, step.input->at("object")); !valid) {
                        return unexpected(valid.error());
                    }
                }
            }
            ++script.sends;
            return {};
        }

        if (action == "show") {
            step.action = ProgramAction::Show;
            auto [type, value] = observation(argument);
            step.field = std::move(type);
            step.input = std::move(value);
            return {};
        }

        if (action == "break" || action == "continue") {
            if (loops.empty() || !argument.empty()) {
                return unexpected("Use break or continue inside a loop without arguments.");
            }

            step.action = action == "break" ? ProgramAction::Break : ProgramAction::Continue;
            step.jump = loops.back().start;
            return {};
        }

        if (action == "endfor" || action == "endwhile" || action == "endrepeat") {
            end_loop(step);

            return {};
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

        if (action == "capture" || action == "set-value") {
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
                return unexpected("Use intercept <c2s|s2c> <packet-id> <100..10000 timeout-ms> as <name> <pass|drop|modify>.");
            }

            string source;
            std::getline(tokens >> std::ws, source);

            const auto value = ProgramExpression(source, bindings, script.functions).interception();
            const auto rule = parse_packet_replacement_rule(value);

            if (!rule) {
                return unexpected(rule.error());
            }

            step.action = ProgramAction::Replace;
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

        if (action == "await-packet" || action == "await-result") {
            step.recover_wait = action == "await-result";
            istringstream tokens(argument);
            string rest;
            tokens >> step.name;
            std::getline(tokens >> std::ws, rest);

            const auto name = step.name;
            const bool local = !scopes.empty();

            if (!program_name(name) || inputs.size() >= maximum_variables ||
                !can_declare(name)) {
                return unexpected("Packet inputs require distinct names within the active binding limit. Use end for local inputs.");
            }

            const auto parsed = await_packet(step, rest);

            if (parsed) {
                if (local) {
                    scopes.back().locals.push_back(script.steps.size());
                    step.name = "@" + to_string(script.steps.size());
                }

                inputs.emplace(step.name, nlohmann::json::object());
                bindings[name] = {{"packet", step.name}};
            }

            return parsed;
        }

        if (action == "await") {
            return await_packet(step, argument);
        }

        if (action == "network-delay") {
            auto configuration = json::object();

            ProgramExpression parser(argument, bindings, script.functions);

            do {
                const auto direction = parser.name();

                if (configuration.contains(direction)) {
                    return unexpected("Duplicate network delay direction.");
                }

                parser.require("=");
                configuration[direction] = parser.expression();
                step.argument_order.push_back(direction);
            } while (parser.take(","));

            parser.finish();

            if (!configuration.is_object() ||
                configuration.empty() ||
                configuration.size() > 2) {
                return unexpected("Network Delay requires a numeric input for c2s, s2c or both.");
            }

            for (const auto& [direction, expression] : configuration.items()) {
                const auto checked = check(expression);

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

            step.action = ProgramAction::NetworkDelay;
            step.input = configuration;

            return {};
        }

        if (action == "wait") {
            return wait(step, argument);
        }

        if (action == "send") {
            return send_packet(step, argument);
        }

        return unexpected("Unknown statement. Use native .m1t commands and close blocks with end.");
    }

    expected<void, string> begin_branch(ProgramStep& step, const string& argument) {
        step.input = expression(argument, "boolean");
        step.action = ProgramAction::If;
        branches.push_back({script.steps.size(), {}, matched_packet});

        return {};
    }

    void begin_alternative(ProgramStep& step) {
        auto& branch = branches.back();
        branch.matched_then = matched_packet;
        matched_packet = branch.matched_before;
        branch.alternative = script.steps.size();
        script.steps[branch.start].jump = script.steps.size() + 1;

        step.action = ProgramAction::Else;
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

    expected<void, string> declare_packet(ProgramStep& step, const string& argument) {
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

        step.action = ProgramAction::Packet;
        step.packet = packet->packet;

        step.direction = packet->direction;

        return {};
    }

    expected<void, string> edit_template(ProgramStep& step, const string& argument) {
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

        step.action = ProgramAction::Set;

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

    expected<void, string> capture_packet(ProgramStep& step, const string& argument) {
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

        step.action = ProgramAction::CapturePacket;

        return {};
    }

    expected<void, string> parse_variable_command(ProgramStep& step, string_view action, const string& argument) {
        istringstream tokens(argument);
        tokens >> step.name;

        if (!program_name(step.name)) {
            return unexpected("Invalid variable or template name.");
        }

        if (action == "set-value") {
            tokens >> step.field;

            if (!templates.contains(step.name) || step.field.empty()) {
                return unexpected("set-value requires a declared template and field path.");
            }

            step.action = ProgramAction::SetValue;
            std::getline(tokens >> std::ws, step.expression);
            step.input = expression(step.expression, "number");
            return {};
        }

        string extra;
        tokens >> step.field;

        if (!matched_packet || step.field.empty() || (tokens >> extra)) {
            return unexpected("capture requires a preceding await and one field path.");
        }

        step.action = ProgramAction::Capture;
        step.expression = step.field;
        const auto name = step.name;
        const auto existing = bindings.find(name);

        if (existing == bindings.end()) {
            declare_variable(step, name, "number");
            return {};
        }

        const auto& binding = existing->second;

        if (!binding.contains("state")) {
            return unexpected("Cannot capture into an input or iteration binding.");
        }

        if (binding.at("type") != "number") {
            return unexpected("Capture requires a numeric variable.");
        }

        step.name = binding.at("state").get<string>();
        step.field = "number";
        return {};
    }

    expected<void, string> replace_next(ProgramStep& step, const string& argument) {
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

        step.action = ProgramAction::Replace;

        if (++script.sends - sends_before_handler > maximum_sends) {
            return unexpected("Script exceeds 64 sends/replacements.");
        }

        script.duration_ms += step.wait_ms + SCRIPT_SEND_SPACING_MS;

        return {};
    }

    expected<void, string> await_packet(ProgramStep& step, const string& argument) {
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

        if (const auto expression = program_wait_predicate(step.condition)) {
            auto scope = bindings;
            scope["candidate"] = {{"packet", "@candidate"}};
            ProgramExpression predicate(*expression, scope, script.functions);
            step.filter = predicate.expression();
            predicate.finish();

            if (program_input_requires_live_state(*step.filter)) {
                return unexpected("Packet predicates cannot read live entity state.");
            }

            inputs.emplace("@candidate", json::object());
            check_expression(*step.filter, "boolean", false);
            inputs.erase("@candidate");
            step.condition.clear();
        } else if (!step.condition.empty() && !field_assignment(step.condition)) {
            return unexpected("Use path=value or when followed by a boolean expression on candidate.");
        }

        step.action = ProgramAction::Await;
        step.direction = selector->direction;
        step.packet.identifier = selector->identifier;
        step.await_ms = milliseconds;
        matched_packet = !step.recover_wait;

        script.duration_ms += milliseconds;

        return {};
    }

    expected<void, string> wait(ProgramStep& step, const string& argument) {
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

        step.action = ProgramAction::Wait;

        script.duration_ms += step.wait_ms;

        return {};
    }

    expected<void, string> send_packet(ProgramStep& step, const string& argument) {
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

        if (++script.sends - sends_before_handler > maximum_sends) {
            return unexpected("Script exceeds 64 sends.");
        }

        script.duration_ms += SCRIPT_SEND_SPACING_MS;

        return {};
    }

    Program script;
    ProgramHandler* handler = nullptr;
    ExpressionBindings global_bindings;
    size_t states = 0;
    size_t sends_before_handler = 0;
    uint64_t duration_before_handler = 0;
    ExpressionBindings bindings;
    vector<Scope> scopes;
    optional<ProgramFunction> function;
    ProgramInputs saved_inputs;
    bool protocol_declared = false;
    bool budget_declared = false;
    std::map<string, PacketTemplate> templates;
    std::set<string> captured_templates;
    size_t template_bytes = 0;
    ProgramInputs inputs;
    size_t shows = 0;
    bool matched_packet = false;
    vector<Branch> branches;
    vector<Loop> loops;
    size_t execution_weight = 1;
    size_t executed_steps = 0;
};

}

expected<void, string> check_script_format(string_view source, string_view extension) {
    string suffix(extension);
    std::ranges::transform(suffix, suffix.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

    if (suffix == ".js" || suffix == ".mjs" || suffix == ".cjs") {
        return unexpected("JavaScript is no longer supported. Keep the original file and rewrite it as a new .m1t program.");
    }

    size_t number = 0;
    while (!source.empty()) {
        ++number;
        const auto end = source.find('\n');
        auto line = source.substr(0, end);
        source.remove_prefix(end == string_view::npos ? source.size() : end + 1);
        line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t")));
        const auto command = line.substr(0, line.find_first_of(" \t\r"));
        const auto argument = line.find_first_not_of(" \t", command.size());

        if (argument != string_view::npos && (line[argument] == '=' || line[argument] == ':')) {
            continue;
        }

        if (command == "event-packet" || command == "event-region" || command == "show-any" ||
            command == "initialize" || command == "initialize-state" || command == "store" ||
            command == "let-input" || command == "set-input" || command == "if-input" ||
            command == "while-input" || command == "foreach") {
            return unexpected("Line " + to_string(number) + ": Unsupported script syntax. Keep the original and rewrite it in a new .m1t file.");
        }

        if (command == "javascript" || line.starts_with("m1tmc.") || line.starts_with("import ") || line.starts_with("export ")) {
            return unexpected("Line " + to_string(number) + ": JavaScript is no longer supported. Keep the original file and rewrite the program using native .m1t functions.");
        }
    }

    return {};
}

expected<Program, string> parse_program(string_view text) {
    if (text.size() <= MAXIMUM_PROGRAM_BYTES) {
        if (const auto format = check_script_format(text); !format) {
            return unexpected(format.error());
        }
    }

    if (text.size() > MAXIMUM_SCRIPT_BYTES) {
        return unexpected("Program exceeds 64 KiB.");
    }

    const auto lines = read_program_source(text);

    if (!lines) {
        return unexpected(lines.error());
    }

    ScriptParser parser;
    try {
        auto script = parser.parse(*lines);

        if (script && !script->protocol_version) {
            const bool fixed_packet = std::ranges::any_of(script->handlers, [](const auto& handler) {
                return handler.identifier.has_value();
            });
            const auto* wire_action = find_program_step(*script, [](const auto& step) {
                return step.action == ProgramAction::Packet ||
                    step.action == ProgramAction::Send ||
                    step.action == ProgramAction::Replace ||
                    step.action == ProgramAction::Await ||
                    step.action == ProgramAction::NetworkDelay;
            });

            if (fixed_packet || wire_action || !program_requires_session(*script)) {
                return unexpected("Use protocol any for observations or Minecraft operations without fixed packet IDs, packet commands or network delay.");
            }
        }

        if (script && !script->webhooks.empty()) {
            if (const auto result = validate_webhook_values(script->steps); !result) {
                return unexpected(result.error());
            }

            for (const auto& [name, function] : script->functions) {
                if (const auto result = validate_webhook_values(function.steps); !result) {
                    return unexpected(result.error());
                }
            }
        }

        return script;
    } catch (const std::invalid_argument& error) {
        return unexpected("Line " + to_string(parser.current_line) + ": " + error.what());
    } catch (const json::exception& error) {
        return unexpected("Line " + to_string(parser.current_line) + ": Invalid value. " + error.what());
    }
}

const ProgramStep* find_program_step(const Program& script, const std::function<bool(const ProgramStep&)>& predicate) {
    for (const auto& step : script.steps) {
        if (predicate(step)) {
            return &step;
        }
    }

    for (const auto& [name, function] : script.functions) {
        for (const auto& step : function.steps) {
            if (predicate(step)) {
                return &step;
            }
        }
    }

    return nullptr;
}

bool program_calculation(ProgramAction action) {
    return action == ProgramAction::Store ||
        action == ProgramAction::If ||
        action == ProgramAction::Else ||
        action == ProgramAction::Repeat ||
        action == ProgramAction::ForEach ||
        action == ProgramAction::EndForEach ||
        action == ProgramAction::While ||
        action == ProgramAction::EndWhile ||
        action == ProgramAction::Break ||
        action == ProgramAction::Continue ||
        action == ProgramAction::Call ||
        action == ProgramAction::Return;
}

bool program_step_reads_live_state(const ProgramStep& step) {
    if (step.filter && program_input_requires_live_state(*step.filter)) {
        return true;
    }

    if (!step.input) {
        return false;
    }

    if (step.action == ProgramAction::Temporal || step.action == ProgramAction::NetworkDelay) {
        return std::ranges::any_of(*step.input, program_input_requires_live_state);
    }

    return program_input_requires_live_state(*step.input);
}

bool program_requires_session(const Program& script) {
    for (const auto& handler : script.handlers) {
        if (handler.kind != ProgramEventKind::Timer || !handler.menu.empty() || (handler.filter && program_input_requires_live_state(*handler.filter))) {
            return true;
        }
    }

    return find_program_step(script, [](const ProgramStep& step) {
        if (program_step_reads_live_state(step)) {
            return true;
        }

        return step.action == ProgramAction::Send ||
            step.action == ProgramAction::Replace ||
            step.action == ProgramAction::Await ||
            step.action == ProgramAction::Capture ||
            step.action == ProgramAction::CapturePacket ||
            step.action == ProgramAction::Minecraft ||
            step.action == ProgramAction::NetworkDelay;
    }) != nullptr;
}

bool program_inputs_require_session(const ProgramInputs& inputs) {
    return std::any_of(inputs.begin(), inputs.end(), [](const auto& item) { return program_entity_reference(item.second); });
}

expected<ProgramInputs, string> parse_program_inputs(string_view text) {
    if (text.size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
        return unexpected("Script inputs exceed 1 MiB.");
    }

    bool invalid = false;
    std::set<string> names;
    const auto value = json::parse(text, [&](int depth, json::parse_event_t event, json& item) {
        if (depth > static_cast<int>(MAXIMUM_NATIVE_VALUE_DEPTH + 1) ||
            (depth == 1 && event == json::parse_event_t::key && !names.insert(item.get<string>()).second)) {
            invalid = true;
        }

        return !invalid;
    }, false);

    if (invalid || !value.is_object()) {
        return unexpected("Supply script inputs as a JSON object with unique names.");
    }

    return value.get<ProgramInputs>();
}

expected<json, string> parse_program_default(string_view type, string_view text) {
    if (text.size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
        return unexpected("The default exceeds the input limit.");
    }
    auto values = parse_program_inputs("{\"value\":" + string(text) + "}");
    if (!values || values->size() != 1 || !values->contains("value")) {
        return unexpected("Enter a single JSON value.");
    }

    auto& value = values->at("value");
    if (!program_input_matches(value, type) || !validate_program_native_value(value)) {
        return unexpected("Enter a valid JSON default of type " + string(type) + ".");
    }

    const auto live = [](const auto& self, const json& item) -> bool {
        if (item.is_object() && item.value("kind", json{}) == "entity_reference") {
            return true;
        }

        return item.is_structured() && std::ranges::any_of(item, [&](const auto& child) { return self(self, child); });
    };
    if (live(live, value)) {
        return unexpected("Bind live entities when starting the program.");
    }

    return std::move(value);
}

std::expected<void, std::string> validate_program_inputs(const Program& script, const ProgramInputs& inputs) {
    if (std::ranges::any_of(inputs, [&](const auto& pair) { return !script.input_types.contains(pair.first); })) {
        return std::unexpected("Bind each declared Script input before running; undeclared inputs are not accepted.");
    }

    std::size_t bytes = 0;

    try {
        for (const auto& [name, type] : script.input_types) {
            const auto& source = inputs.contains(name) ? inputs : script.input_defaults;
            const auto value = source.find(name);

            if (value == source.end() || !program_input_matches(value->second, type)) {
                return std::unexpected("Script input is missing or has the wrong type: " + name);
            }

            if (value->second.is_object() &&
                value->second.value("kind", nlohmann::json{}) == "entity_reference" &&
                !program_entity_reference(value->second)) {
                return std::unexpected("Malformed live entity input: " + name);
            }

            const auto checked = validate_program_native_value(value->second);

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

expected<Program, string> load_program(const std::filesystem::path& path) {
    if (const auto format = check_script_format({}, path.extension().string()); !format) {
        return unexpected(format.error());
    }

    const auto text = read_bounded_file(path, MAXIMUM_PROGRAM_BYTES);
    return text ? parse_program(*text) : unexpected(text.error());
}

}
