// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExperimentValue.hpp"

#include <cstddef>
#include <vector>

namespace m1tmc {

struct ExperimentSourceLine {
    std::size_t number;
    std::string text;
    bool modern = false;
};

std::expected<std::vector<ExperimentSourceLine>, std::string> expand_experiment_repeats(std::string_view text);
std::expected<bool, std::string> evaluate_experiment_condition(std::string_view expression, const ExperimentVariables& variables, bool validate_only = false);

}
