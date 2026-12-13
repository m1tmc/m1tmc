// SPDX-License-Identifier: MPL-2.0

#include "control/PacketReplacement.hpp"

#include "control/ExperimentExpression.hpp"
#include "control/ExperimentLibrary.hpp"
#include "control/ExperimentValue.hpp"

#include <set>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::set;
using std::size_t;
using std::string;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_RULE_BYTES = 8192;
constexpr size_t MAXIMUM_FIELD_PATH_BYTES = 256;
constexpr unsigned MAXIMUM_EXPRESSION_NODES = 64;
constexpr unsigned MAXIMUM_EXPRESSION_DEPTH = 8;

}

expected<PacketReplacementRule, string> parse_packet_replacement_rule(const json& value) {
    try {
        if (!value.is_object() || value.dump().size() > MAXIMUM_RULE_BYTES) {
            return unexpected("Interception requires a rule object within 8192 bytes.");
        }

        const bool modifies = value.value("decision", string{}) == "modify";
        size_t required_properties = 4;

        if (modifies) {
            const bool combined_assignment = value.contains("edits") || value.contains("payload");
            required_properties = combined_assignment ? 5 : 6;
        }

        if (value.size() != required_properties) {
            return unexpected("Interception requires input, condition, decision and continuous; Modify also requires field assignments or a Bytes payload.");
        }

        PacketReplacementRule rule;
        rule.input = value.at("input").get<string>();
        rule.condition = value.at("condition");
        rule.decision = value.at("decision").get<string>();
        rule.continuous = value.at("continuous").get<bool>();

        const bool valid_decision = rule.decision == "pass" || rule.decision == "drop" || rule.decision == "modify";

        if (!experiment_name(rule.input) || !valid_decision) {
            return unexpected("Interception requires a named packet input and Pass, Drop or Modify decision.");
        }

        if (rule.decision == "modify" && value.contains("payload")) {
            rule.payload = value.at("payload");
        } else if (rule.decision == "modify") {
            json edits;

            if (value.contains("edits")) {
                edits = value.at("edits");
            } else {
                edits = json::array({json{
                    {"field", value.at("field")},
                    {"value", value.at("value")}
                }});
            }

            if (!edits.is_array() || edits.empty() || edits.size() > MAXIMUM_PACKET_FIELD_ASSIGNMENTS) {
                return unexpected("Modify requires 1..16 structured assignments.");
            }

            set<string> fields;

            for (const auto& edit : edits) {
                if (!edit.is_object() || edit.size() != 2) {
                    return unexpected("Each assignment requires field and value.");
                }

                const auto field = edit.at("field").get<string>();

                if (field.empty() ||
                    field.size() > MAXIMUM_FIELD_PATH_BYTES ||
                    field.find_first_of("= \t\r\n") != string::npos ||
                    !fields.insert(field).second) {
                    return unexpected("Modify requires distinct supported field paths of 1..256 bytes.");
                }

                rule.edits.push_back({field, edit.at("value")});
            }
        }

        unsigned nodes = 0;
        bool live_state = false;
        const auto validate_expression = [&](const auto& self, const json& expression, unsigned depth) -> bool {
            if (expression.contains("operation") &&
                expression["operation"].is_string() &&
                ExperimentExpression::requires_live_state(expression["operation"].get_ref<const string&>())) {
                live_state = true;

                return false;
            }

            if (++nodes > MAXIMUM_EXPRESSION_NODES || depth > MAXIMUM_EXPRESSION_DEPTH) {
                return false;
            }

            if (!expression.is_object()) {
                return expression.is_primitive() && !expression.is_null();
            }

            if (expression.size() == 1 && expression.contains("bytes")) {
                return experiment_input_matches(expression["bytes"], "bytes") && expression["bytes"].size() <= MAXIMUM_NATIVE_BYTE_VALUE_BYTES;
            }

            if (expression.size() == 4 &&
                expression.contains("collection") &&
                expression.contains("type") &&
                expression.contains("valueType") &&
                expression.contains("inputs") &&
                expression["inputs"].is_array()) {
                const auto operation = expression["collection"].get<string>();
                const bool supported_operation = operation == "slice" || operation == "replace" || operation == "length" || operation == "lookup";

                if (expression["type"] != "bytes" || !supported_operation) {
                    return false;
                }

                for (const auto& input : expression["inputs"]) {
                    if (!self(self, input, depth + 1)) {
                        return false;
                    }
                }

                return true;
            }

            if (expression.size() == 1 && expression.contains("packet")) {
                rule.reads_packet = true;

                return expression["packet"] == rule.input;
            }

            if (expression.size() == 3 &&
                expression.contains("get") &&
                expression.contains("type") &&
                expression.contains("input")) {
                return self(self, expression["input"], depth + 1);
            }

            if (expression.size() == 2 &&
                expression.contains("operation") &&
                expression["operation"].is_string() &&
                !experiment_library_operation(expression["operation"].get_ref<const string&>()) &&
                expression.contains("inputs") &&
                expression["inputs"].is_array()) {
                for (const auto& input : expression["inputs"]) {
                    if (!self(self, input, depth + 1)) {
                        return false;
                    }
                }

                return true;
            }

            return false;
        };

        if (!validate_expression(validate_expression, rule.condition, 0)) {
            if (live_state) {
                return unexpected("Live entity state is unavailable in inline interception. Use an asynchronous workflow.");
            }

            return unexpected("Inline interception supports only primitive values, Read value and native Operations, within 64 expressions and depth 8.");
        }

        const ExperimentInputs inputs{{rule.input, json::object()}};
        const auto condition = evaluate_experiment_input(rule.condition, {}, true, inputs);

        if (!condition || !condition->is_boolean()) {
            return unexpected(condition ? "Interception condition must be boolean." : condition.error());
        }

        for (const auto& edit : rule.edits) {
            if (!validate_expression(validate_expression, edit.value, 0)) {
                if (live_state) {
                    return unexpected("Live entity state is unavailable in inline interception. Use an asynchronous workflow.");
                }

                return unexpected("Inline assignments share the 64-expression and depth-8 limits.");
            }

            const auto replacement = evaluate_experiment_input(edit.value, {}, true, inputs);

            if (!replacement || (!replacement->is_number() && !replacement->is_boolean() && !replacement->is_string())) {
                return unexpected(replacement ? "Modify requires a number, boolean or string field value." : replacement.error());
            }
        }

        if (rule.payload) {
            if (!validate_expression(validate_expression, *rule.payload, 0)) {
                if (live_state) {
                    return unexpected("Live entity state is unavailable in inline interception. Use an asynchronous workflow.");
                }

                return unexpected("Raw payloads share the 64-expression and depth-8 limits.");
            }

            const auto payload = evaluate_experiment_input(*rule.payload, {}, true, inputs);

            if (!payload || !experiment_input_matches(*payload, "bytes") || payload->size() > MAXIMUM_NATIVE_BYTE_VALUE_BYTES) {
                return unexpected(payload ? "Raw Modify requires Bytes within 4096 bytes." : payload.error());
            }
        }

        return rule;
    } catch (const json::exception&) {
        return unexpected("Invalid interception rule properties or types.");
    }
}

}
