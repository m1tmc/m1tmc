// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentValue.hpp"

#include <cstdio>
#include <exception>

namespace {

using m1tmc::evaluate_experiment_input;
using m1tmc::test::require;
using nlohmann::json;
using std::string;
using std::vector;

json operation(const char* name, std::initializer_list<json> operands) {
    return {{"operation", name}, {"inputs", json::array_t(operands)}};
}

json collection(const char* name, const char* type, const char* element_type, std::initializer_list<json> operands) {
    return {{"collection", name}, {"type", type}, {"valueType", element_type}, {"inputs", json::array_t(operands)}};
}

void check_operation_results_and_types() {
    struct Scenario {
        const char* name;
        json expression;
        json expected;
    };
    const vector<Scenario> scenarios{
        {"add", operation("add", {2, 3}), 5},
        {"subtract", operation("subtract", {2, 3}), -1},
        {"multiply", operation("multiply", {2, 3}), 6},
        {"divide", operation("divide", {3, 2}), 1.5},
        {"equal", operation("equal", {"a", "a"}), true},
        {"not equal", operation("not_equal", {false, true}), true},
        {"less", operation("less", {2, 3}), true},
        {"less equal", operation("less_equal", {3, 3}), true},
        {"greater", operation("greater", {2, 3}), false},
        {"greater equal", operation("greater_equal", {3, 3}), true},
        {"and", operation("and", {true, false}), false},
        {"or", operation("or", {false, true}), true},
        {"not", operation("not", {true}), false},
        {"contains", operation("contains", {"abc", "bc"}), true},
        {"text concat", operation("concat", {"a", "b"}), "ab"},
        {"bytes concat", operation("concat", {json{{"bytes", {0, 255}}}, json{{"bytes", {1}}}}), json::array({0, 255, 1})},
        {"number to string", operation("to_string", {1.5}), "1.5"},
        {"Boolean to string", operation("to_string", {false}), "false"},
        {"string to Boolean", operation("to_boolean", {"true"}), true},
        {"string to number", operation("to_number", {"-1.25"}), -1.25}
    };

    for (const auto& scenario : scenarios) {
        const auto result = evaluate_experiment_input(scenario.expression, {});

        require(result.has_value(), string(scenario.name) + " must evaluate successfully.");
        require(*result == scenario.expected, string(scenario.name) + " must preserve its native result value and type.");
    }
}

void check_conversion_and_arithmetic_failures() {
    struct Failure {
        json expression;
        const char* error;
    };
    const vector<Failure> scenarios{
        {operation("divide", {1, 0}), "Division by zero."},
        {operation("add", {9007199254740991.0, 1}), "Numeric value must be finite and within +/-9007199254740991."},
        {operation("add", {1, true}), "Operation inputs must have the same type."},
        {operation("to_boolean", {"TRUE"}), "Boolean conversion requires exactly true or false."},
        {operation("to_number", {" 1"}), "Number conversion requires a complete decimal number without whitespace."},
        {operation("to_number", {"1tail"}), "Number conversion requires a complete decimal number without whitespace."},
        {operation("to_number", {"nan"}), "Numeric value must be finite and within +/-9007199254740991."}
    };

    for (const auto& scenario : scenarios) {
        const auto result = evaluate_experiment_input(scenario.expression, {});

        require(!result, "An invalid conversion, type combination or arithmetic result must fail explicitly.");
        require(result.error() == scenario.error, "Each operation failure must retain its specific runtime diagnostic.");
    }

    require(evaluate_experiment_input(operation("divide", {1, 0}), {}, true).has_value(), "Validation must check types without executing division or rejecting a runtime-only zero denominator.");
}

void check_observer_order_and_short_circuit() {
    const auto expression = operation("multiply", {operation("add", {2, 3}), 4});
    vector<string> paths;
    const auto result = evaluate_experiment_input(expression, {}, false, {}, [&](const auto& path, const auto&, const auto& value) {
        require(value.has_value(), "Every visited node in the valid expression must report its successful result.");

        paths.push_back(path);
    });

    require(result && *result == 20, "Separating operation application must preserve nested arithmetic results.");
    require(paths == vector<string>{"/inputs/0/inputs/0", "/inputs/0/inputs/1", "/inputs/0", "/inputs/1", ""}, "Observers must retain left-to-right, child-before-parent order and exact expression paths.");

    paths.clear();
    const auto missing = json{{"variable", "missing"}};
    const auto skipped = evaluate_experiment_input(
        operation("and", {false, missing}), {}, false, {}, [&](const auto& path, const auto&, const auto&) {
            paths.push_back(path);
        });

    require(skipped && *skipped == false, "A false conjunction must skip the right operand.");
    require(paths == vector<string>{"/inputs/0", ""}, "An unvisited operand must not report a value or a failure.");
    require(!evaluate_experiment_input(operation("and", {false, missing}), {}, true), "Passive validation must check both operands.");

    paths.clear();
    const auto unsupported =
        evaluate_experiment_input(operation("add", {true, missing}), {}, false, {}, [&](const auto& path, const auto&, const auto&) {
            paths.push_back(path);
        });

    require(!unsupported && unsupported.error() == "Unsupported operation or operand type.", "An unsupported left operand must fail before evaluating an unrelated right-hand error.");
    require(paths == vector<string>{"/inputs/0", ""}, "A rejected operation type must not evaluate or observe its right operand.");

    paths.clear();

    require(evaluate_experiment_input(expression, {}, true, {}, [&](const auto& path, const auto&, const auto&) {
        paths.push_back(path);
    }).has_value(), "Validation must still accept the same nested expression.");
    require(paths.empty(), "Validation must not publish runtime observation feedback.");
}

void check_collection_ranges_and_owned_results() {
    const json bytes{{"bytes", {0, 128, 255}}};
    const auto sliced = evaluate_experiment_input(collection("slice", "bytes", "number", {bytes, 1, 2}), {});

    require(sliced && *sliced == json::array({128, 255}), "Slice must use zero-based offsets and exact byte values.");

    const auto replaced = evaluate_experiment_input(collection("replace", "bytes", "number", {bytes, 1, 1, json{{"bytes", {7, 8}}}}), {});

    require(replaced && *replaced == json::array({0, 7, 8, 255}), "Replace must preserve bytes on both sides of its selected range.");
    require(bytes.at("bytes") == json::array({0, 128, 255}), "Collection operations must not mutate the original expression or its literal payload.");

    const auto outside = evaluate_experiment_input(collection("slice", "bytes", "number", {bytes, 2, 2}), {});

    require(!outside && outside.error() == "Byte range exceeds the input payload.", "Byte ranges must fail before slicing beyond the observed input.");

    const auto fractional = evaluate_experiment_input(collection("slice", "bytes", "number", {bytes, 0.5, 1}), {});

    require(!fractional && fractional.error() == "Byte offset and length require integers within 0..4096.", "Byte offsets must remain bounded integers.");

    const auto missing_argument = evaluate_experiment_input(collection("slice", "bytes", "number", {bytes, 1}), {});

    require(!missing_argument && missing_argument.error() == "Incorrect collection input count.", "Collection arity must be checked before evaluating arguments.");

    const json list{{"object", {{"items", json::array({"first", "second"})}}}};
    const json items{{"get", "/items"}, {"type", "list"}, {"input", list}};
    const auto appended = evaluate_experiment_input(collection("append", "list", "string", {items, "third"}), {});

    require(appended && *appended == json::array({"first", "second", "third"}), "List operations must preserve their declared element type.");

    const auto absent = evaluate_experiment_input(collection("lookup", "list", "string", {items, 2}), {});

    require(!absent && absent.error() == "Collection key or index is missing.", "Missing list entries must remain unavailable rather than inventing values.");
}

void check_live_entity_reads_remain_execution_only() {
    unsigned reads = 0;
    const auto expression = operation("entity_state", {json{{"object", json::object()}}});
    const auto reader = [&](const json&) -> std::expected<json, string> {
        ++reads;

        return json::object();
    };

    require(evaluate_experiment_input(expression, {}, true, {}, {}, reader).has_value(), "Validation must inspect the operation type without reading live state.");
    require(reads == 0, "Preparing an expression must execute no live entity reads.");

    const auto invalid = evaluate_experiment_input(expression, {}, false, {}, {}, reader);

    require(!invalid && invalid.error() == "Read live entity state requires a tracked reference created from World or Entities.", "Runtime entity reads must validate the lifetime-bound reference before invoking a reader.");
    require(reads == 0, "An invalid entity reference must not invoke the live reader.");

    const json reference{{"kind", "entity_reference"}, {"entityId", 42}, {"localPlayer", false}, {"session", "recorded-connection"}, {"world", "3"}, {"lifetime", "7"}, {"protocolGeneration", "5"}};
    const auto valid_expression = operation("entity_state", {json{{"object", reference}}});
    const auto unavailable = evaluate_experiment_input(valid_expression, {});

    require(!unavailable && unavailable.error() == "Live entity state is unavailable in this execution context.", "A valid identity still requires an explicitly supplied execution-context reader.");

    const auto observed = evaluate_experiment_input(valid_expression, {}, false, {}, {}, [&](const json& requested) -> std::expected<json, string> {
        require(requested == reference, "The reader must receive the exact connection, generation, world and lifetime reference.");

        ++reads;

        return json{{"entityId", 42}, {"positionAvailable", false}};
    });

    require(observed && *observed == json{{"entityId", 42}, {"positionAvailable", false}}, "Successful live reads must preserve the reader's owned result.");
    require(reads == 1, "Executing one live-read operation must invoke its reader exactly once.");
}

}

int main() {
    try {
        check_operation_results_and_types();
        check_conversion_and_arithmetic_failures();
        check_observer_order_and_short_circuit();
        check_collection_ranges_and_owned_results();
        check_live_entity_reads_remain_execution_only();
        std::puts("PASS: native operation results, error ordering, observer paths, collection bounds and validation isolation");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
