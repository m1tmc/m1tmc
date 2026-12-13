#include "control/ExperimentExpression.hpp"

#include "codec/FloatParsing.hpp"
#include "control/ExperimentLibrary.hpp"
#include "control/PacketHex.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::string;
using std::string_view;

namespace {

constexpr ExperimentOperator operators[] = {
    {"or", 1, "or"},
    {"and", 2, "and"},
    {"==", 3, "equal"},
    {"!=", 3, "not_equal"},
    {"<=", 4, "less_equal"},
    {">=", 4, "greater_equal"},
    {"<", 4, "less"},
    {">", 4, "greater"},
    {"+", 5, "add"},
    {"-", 5, "subtract"},
    {"*", 6, "multiply"},
    {"/", 6, "divide"},
    {"%", 6, "remainder"}
};

bool identifier_character(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool collection_operation(string_view name) {
    return name == "append" || name == "put" || name == "lookup" || name == "length" || name == "slice" || name == "replace";
}

}

const ExperimentOperator* experiment_binary_operator(string_view operation) {
    const auto found = std::ranges::find(operators, operation, &ExperimentOperator::operation);
    return found == std::end(operators) ? nullptr : found;
}

std::optional<string_view> experiment_wait_predicate(string_view condition) {
    const auto first = condition.find_first_not_of(" \t");

    if (first == string_view::npos) {
        return std::nullopt;
    }

    condition.remove_prefix(first);

    if (condition.starts_with("when ") || condition.starts_with("when\t")) {
        return condition.substr(5);
    }

    return std::nullopt;
}

bool ExperimentExpression::requires_live_state(string_view operation) {
    return operation == "entity_state" || operation == "resolve_entity";
}

bool ExperimentExpression::native_call(string_view name) {
    return experiment_library_operation(name) ||
        experiment_operation_unary(name) ||
        collection_operation(name) ||
        name == "concat" ||
        name == "contains" ||
        name == "bytes" ||
        name == "range" ||
        name == "index" ||
        name.starts_with("read_") ||
        name.starts_with("lookup_");
}

ExperimentExpression::ExperimentExpression(string_view source, const ExperimentBindings& bindings, const std::map<string, ExperimentFunction>& functions)
    : source(source), bindings(bindings), functions(functions) {}

std::expected<std::vector<ExperimentExpression::Reference>, string> ExperimentExpression::references(string_view source) {
    const ExperimentBindings bindings;
    const std::map<string, ExperimentFunction> functions;
    std::vector<Reference> result;
    ExperimentExpression parser(source, bindings, functions);
    parser.collected = &result;

    try {
        parser.expression();
        parser.finish();
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }

    return result;
}

void ExperimentExpression::spaces() {
    while (offset < source.size() && (source[offset] == ' ' || source[offset] == '\t')) {
        ++offset;
    }
}

void ExperimentExpression::error(const string& reason) const {
    throw std::invalid_argument("At byte " + std::to_string(offset + 1) + " of the expression: " + reason);
}

bool ExperimentExpression::take(string_view token) {
    spaces();
    const auto rest = source.substr(offset);

    if (!rest.starts_with(token)) {
        return false;
    }

    if (identifier_character(token.back()) && rest.size() > token.size() && identifier_character(rest[token.size()])) {
        return false;
    }

    offset += token.size();
    return true;
}

void ExperimentExpression::require(string_view token) {
    if (!take(token)) {
        error("Expected '" + string(token) + "'.");
    }
}

void ExperimentExpression::finish() {
    spaces();

    if (offset != source.size()) {
        error("Unexpected token. Check the operator or closing delimiter.");
    }
}

string ExperimentExpression::name() {
    spaces();
    const auto start = offset;

    while (offset < source.size() && identifier_character(source[offset])) {
        ++offset;
    }

    const string result(source.substr(start, offset - start));

    if (!experiment_name(result)) {
        error("Expected an ASCII name of 1 to 32 characters.");
    }

    return result;
}

string ExperimentExpression::type() {
    auto result = name();

    if (!experiment_input_placeholder(result)) {
        error("Unknown type " + result + ".");
    }

    return result;
}

std::size_t ExperimentExpression::count() {
    spaces();
    std::size_t value = 0;
    const auto parsed = std::from_chars(source.data() + offset, source.data() + source.size(), value);

    if (parsed.ec != std::errc{}) {
        error("Expected an unsigned integer.");
    }

    offset = parsed.ptr - source.data();
    return value;
}

std::uint64_t ExperimentExpression::duration() {
    const auto amount = count();
    const auto unit = take("ms") ? 1u : take("s") ? 1000u : take("m") ? 60000u : 0u;

    if (!unit || !amount || amount > 86400000 / unit) {
        error("Use a positive duration up to 24 hours in ms, s or m.");
    }

    return amount * unit;
}

string ExperimentExpression::quoted() {
    spaces();
    const auto start = offset;
    require("\"");

    while (offset < source.size()) {
        const auto c = source[offset++];

        if (c == '"') {
            auto value = json::parse(source.substr(start, offset - start), nullptr, false);

            if (!value.is_string()) {
                error("Invalid string or escape sequence.");
            }

            return value.get<string>();
        }

        if (c == '\\' && offset < source.size()) {
            ++offset;
        }
    }

    error("Unterminated string.");
}

json ExperimentExpression::expression(unsigned depth, unsigned precedence) {
    if (depth > 16 || ++nodes > MAXIMUM_NATIVE_VALUE_NODES) {
        error("Expression exceeds its nesting or operation limit.");
    }

    auto left = primary(depth);

    while (true) {
        if (take(".")) {
            const auto field = name();
            left = {{"access", field}, {"input", std::move(left)}};
        } else if (take("[")) {
            auto key = expression(depth + 1);
            require("]");
            left = {{"access", std::move(key)}, {"input", std::move(left)}};
        } else {
            break;
        }

        if (++depth > 16) {
            error("Too many nested property accesses.");
        }
    }

    unsigned chain = 0;

    while (true) {
        const auto found = std::ranges::find_if(operators, [&](const ExperimentOperator& op) {
            return op.precedence >= precedence && take(op.token);
        });

        if (found == std::end(operators)) {
            return left;
        }

        if (++chain > 16) {
            error("Too many nested operations.");
        }

        auto right = expression(depth + 1, found->precedence + 1);
        left = {{"operation", found->operation}, {"inputs", json::array({std::move(left), std::move(right)})}};
    }
}

json ExperimentExpression::primary(unsigned depth) {
    if (take("(")) {
        auto result = expression(depth + 1);
        require(")");
        return result;
    }

    for (const auto& [token, op] : {std::pair{"-", "negate"}, {"+", "positive"}, {"not", "not"}}) {
        if (take(token)) {
            auto operand = expression(depth + 1, 7);
            const json unary{{"operation", op}, {"inputs", json::array({operand})}};

            if (operand.is_number() && string_view(op) != "not") {
                const auto literal = evaluate_experiment_input(unary, {});

                if (!literal) {
                    error(literal.error());
                }

                return *literal;
            }

            return unary;
        }
    }

    if (take("[")) {
        auto items = json::array();

        if (!take("]")) {
            do {
                items.push_back(expression(depth + 1));
            } while (take(","));

            require("]");
        }

        if (experiment_list_literal(items)) {
            return items;
        }

        return {{"list", std::move(items)}};
    }

    if (take("{")) {
        auto fields = json::object();
        auto order = json::array();

        if (!take("}")) {
            do {
                spaces();
                auto key = source.substr(offset).starts_with('"') ? quoted() : name();

                if (fields.contains(key)) {
                    error("Duplicate property " + key + ".");
                }

                require(":");
                fields[key] = expression(depth + 1);
                order.push_back(key);
            } while (take(","));

            require("}");
        }

        const bool constant = std::ranges::all_of(fields, [](const json& field) {
            return !field.is_object() || field.contains("object") || field.contains("literal") || field.contains("bytes");
        });

        if (!constant) {
            if (!std::is_sorted(order.begin(), order.end())) {
                return {{"fields", std::move(fields)}, {"order", std::move(order)}};
            }

            return {{"fields", std::move(fields)}};
        }

        for (auto& field : fields) {
            if (field.is_object()) {
                auto value = std::move(field.front());
                field = std::move(value);
            }
        }

        return {{"object", std::move(fields)}};
    }

    spaces();
    const auto rest = source.substr(offset);

    if (rest.empty() || rest.front() == ')' || rest.front() == ']' || rest.front() == '}') {
        error("Expected a value.");
    }

    if (rest.front() == '"') {
        return quoted();
    }

    if ((rest.front() >= '0' && rest.front() <= '9') || rest.front() == '.') {
        const auto digits = rest.find_first_not_of("0123456789");

        if (digits == string_view::npos || (rest[digits] != '.' && rest[digits] != 'e' && rest[digits] != 'E')) {
            std::uint64_t number = 0;
            const auto parsed = std::from_chars(rest.data(), rest.data() + rest.size(), number);

            if (parsed.ec != std::errc{}) {
                error("Integer literal exceeds 64 bits.");
            }

            offset += parsed.ptr - rest.data();
            return number;
        }

        double number = 0;
        const auto parsed = parse_float(rest.data(), rest.data() + rest.size(), number);

        if (parsed.ec != std::errc{} || parsed.ptr == rest.data()) {
            error("Invalid decimal literal.");
        }

        offset += parsed.ptr - rest.data();
        return number;
    }

    const auto start = offset;
    const string id = name();

    if (take("(")) {
        const auto function = functions.find(id);

        if (function != functions.end() && function->second.result.empty()) {
            error(id + " has no result. Use call " + id + "(...) as a statement.");
        }

        return call(id, depth);
    }

    if (const auto found = bindings.find(id); found != bindings.end()) {
        return found->second;
    }

    if (id == "true" || id == "false") {
        return id == "true";
    }

    if (id == "null") {
        return {{"literal", nullptr}};
    }

    if (collected) {
        collected->push_back({start, id});
        return {{"input", id}};
    }

    error("Unknown variable: " + id);
}

string ExperimentExpression::known_type(const json& expression) const {
    if (expression.is_array() || expression.contains("list")) {
        return "list";
    }

    if (expression.contains("bytes")) {
        return "bytes";
    }

    if (expression.contains("operation")) {
        const auto& operation = expression.at("operation").get_ref<const string&>();

        if (const auto* library = experiment_library_operation(operation)) {
            return string(library->result);
        }
    }

    if (expression.contains("invoke")) {
        return functions.at(expression.at("invoke").get<string>()).result;
    }

    if (expression.contains("collection")) {
        const auto& operation = expression.at("collection");

        if (operation == "lookup") {
            return expression.at("valueType").get<string>();
        }

        if (operation == "length") {
            return "number";
        }

        if (operation == "slice" || operation == "replace") {
            return "bytes";
        }

        if (operation == "append") {
            return "list";
        }
    }

    if (expression.contains("type")) {
        return expression.at("type").get<string>();
    }

    if (expression.contains("input") && expression.at("input").is_string()) {
        const auto key = "type:" + expression.at("input").get<string>();

        if (bindings.contains(key)) {
            return bindings.at(key).get<string>();
        }
    }

    if (expression.contains("object") || expression.contains("fields")) {
        return "object";
    }

    return {};
}

json ExperimentExpression::call(const string& id, unsigned depth) {
    if (id == "index") {
        const auto item = name();
        const auto start = offset - item.size();
        require(")");

        if (collected) {
            collected->push_back({start, item});
            return {{"iteration", item}, {"output", "index"}, {"type", "number"}};
        }

        if (!bindings.contains(item) || !bindings.at(item).contains("iteration")) {
            error("index requires a current iteration variable.");
        }

        return {{"iteration", bindings.at(item).at("iteration")}, {"output", "index"}, {"type", "number"}};
    }

    if (id == "range") {
        const auto length = count();
        require(")");

        if (length > MAXIMUM_COLLECTION_ENTRIES) {
            error("A range has at most 1024 items.");
        }

        auto items = json::array();

        for (std::size_t index = 0; index < length; ++index) {
            items.push_back(index);
        }

        return items;
    }

    if (id == "bytes") {
        const auto text = quoted();
        require(")");
        const auto data = parse_packet_hex(text);

        if (!data || data->size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
            error("Expected at most 4096 complete hexadecimal bytes.");
        }

        auto bytes = json::array();

        for (const auto byte : *data) {
            bytes.push_back(std::to_integer<unsigned>(byte));
        }

        return {{"bytes", std::move(bytes)}};
    }

    auto arguments = json::array();

    if (!take(")")) {
        do {
            arguments.push_back(expression(depth + 1));
        } while (take(","));

        require(")");
    }

    const auto check_arguments = [&](const auto& parameters) {
        if (arguments.size() != parameters.size()) {
            error("Wrong number of arguments for " + id + ".");
        }

        for (std::size_t index = 0; index < arguments.size(); ++index) {
            const auto& [parameter, expected] = parameters[index];
            const auto actual = known_type(arguments[index]);

            if (expected != "auto" && !actual.empty() && actual != "auto" && actual != expected) {
                error(id + " expects " + string(expected) + " for " + string(parameter) + ".");
            }
        }
    };

    if (const auto function = functions.find(id); function != functions.end()) {
        check_arguments(function->second.parameters);
        return {{"invoke", id}, {"inputs", std::move(arguments)}};
    }

    if (const auto* library = experiment_library_operation(id)) {
        check_arguments(library->parameters);
        return {{"operation", id}, {"inputs", std::move(arguments)}};
    }

    if (id.starts_with("read_")) {
        if (arguments.size() != 2 || !arguments[1].is_string()) {
            error("A typed read needs a value and a quoted property path.");
        }

        return {{"get", arguments[1]}, {"type", id.substr(5)}, {"input", arguments[0]}};
    }

    if (collection_operation(id) || id.starts_with("lookup_")) {
        const auto lookup = id.starts_with("lookup_");
        const auto kind = arguments.empty() ? string{} : known_type(arguments.front());

        return {
            {"collection", lookup ? "lookup" : id},
            {"type", kind.empty() ? "auto" : kind},
            {"valueType", lookup ? id.substr(7) : "auto"},
            {"inputs", std::move(arguments)}
        };
    }

    if (id == "concat" && std::ranges::any_of(arguments, [&](const auto& item) { return known_type(item) == "list"; })) {
        error("Use append for a list. concat accepts strings or bytes.");
    }

    if (!collected && !native_call(id)) {
        error("Unknown function: " + id);
    }

    return {{"operation", id}, {"inputs", std::move(arguments)}};
}

ExperimentFunction ExperimentExpression::signature() {
    ExperimentFunction function;
    function.name = name();

    if (functions.contains(function.name) ||
        function.name == "persistent_entity" ||
        (native_call(function.name) && !experiment_library_operation(function.name))) {
        error("Function already defined: " + function.name);
    }

    std::set<string> names;
    require("(");

    if (!take(")")) {
        do {
            auto parameter = name();

            if (!names.insert(parameter).second || names.size() > 16) {
                error("Use up to 16 distinct parameter names.");
            }

            require(":");
            function.parameters.emplace_back(parameter, type());
        } while (take(","));

        require(")");
    }

    if (take("->")) {
        function.result = type();
    }

    finish();
    return function;
}

json ExperimentExpression::statement_call() {
    const auto id = name();
    const auto function = functions.find(id);

    if (function == functions.end() || !function->second.result.empty()) {
        error("Use call with a previously defined function that has no result.");
    }

    require("(");
    auto invocation = call(id, 0);
    finish();
    return invocation;
}

json ExperimentExpression::interception() {
    require("as");
    const auto input = name();
    const auto decision = name();
    const bool continuous = take("continuous");
    ExperimentBindings scope{{input, {{"packet", input}}}};
    ExperimentExpression body(source.substr(offset), scope, functions);

    json rule{{"input", input}, {"decision", decision}, {"continuous", continuous}, {"condition", true}};

    if (body.take("when")) {
        rule["condition"] = body.expression();
    }

    if (body.take("payload")) {
        rule["payload"] = body.expression();
    }

    while (body.take("set")) {
        const auto field = body.quoted();
        body.require("=");
        rule["edits"].push_back({{"field", field}, {"value", body.expression()}});
    }

    body.finish();

    const auto bind_bytes = [](const auto& self, json& value) -> void {
        if (!value.is_structured()) {
            return;
        }

        if (value.contains("collection") && value.at("type") == "auto") {
            value["type"] = "bytes";
        }

        for (auto& child : value) {
            self(self, child);
        }
    };

    bind_bytes(bind_bytes, rule);
    return rule;
}

std::expected<json, string> evaluate_experiment_expression(string_view text, const ExperimentVariables& variables, bool validate_only, ExperimentWork* work) {
    if (text.size() > 512) {
        return std::unexpected("Expression exceeds 512 characters.");
    }

    ExperimentBindings bindings;

    for (const auto& [name, value] : variables) {
        bindings[name] = {{"variable", name}};
    }

    try {
        const std::map<string, ExperimentFunction> functions;
        ExperimentExpression parser(text, bindings, functions);
        const auto expression = parser.expression();
        parser.finish();

        return evaluate_experiment_input(expression, variables, validate_only, {}, {}, {}, {}, nullptr, work);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

}
