#pragma once

#include "control/ExperimentScript.hpp"

namespace m1tmc {

using ExperimentBindings = std::map<std::string, nlohmann::json>;

struct ExperimentOperator {
    std::string_view token;
    unsigned precedence;
    std::string_view operation;
};

const ExperimentOperator* experiment_binary_operator(std::string_view operation);
std::optional<std::string_view> experiment_wait_predicate(std::string_view condition);

class ExperimentExpression {
public:
    struct Reference {
        std::size_t offset;
        std::string name;
    };

    static std::expected<std::vector<Reference>, std::string> references(std::string_view source);
    static bool native_call(std::string_view name);
    static bool requires_live_state(std::string_view operation);

    ExperimentExpression(std::string_view source, const ExperimentBindings& bindings, const std::map<std::string, ExperimentFunction>& functions);

    nlohmann::json expression(unsigned depth = 0, unsigned precedence = 1);
    std::string known_type(const nlohmann::json& expression) const;
    ExperimentFunction signature();
    nlohmann::json statement_call();
    nlohmann::json interception();
    std::string quoted();
    std::string name();
    std::string type();
    std::size_t count();
    std::uint64_t duration();
    bool take(std::string_view token);
    void require(std::string_view token);
    void finish();
    [[noreturn]] void error(const std::string& reason) const;

private:
    void spaces();
    nlohmann::json primary(unsigned depth);
    nlohmann::json call(const std::string& name, unsigned depth);

    std::string_view source;
    const ExperimentBindings& bindings;
    const std::map<std::string, ExperimentFunction>& functions;
    std::size_t offset = 0;
    std::size_t nodes = 0;
    std::vector<Reference>* collected = nullptr;
};

std::expected<nlohmann::json, std::string> evaluate_experiment_expression(std::string_view text, const ExperimentVariables& variables, bool validate_only, ExperimentWork* work = nullptr);

}
