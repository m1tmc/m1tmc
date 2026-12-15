// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/Program.hpp"

#include <cstddef>
#include <vector>

namespace m1tmc {

struct ProgramSourceLine {
    std::size_t number;
    std::string text;
};

const ProgramStep* find_program_step(const Program& script, const std::function<bool(const ProgramStep&)>& predicate);
bool program_calculation(ProgramAction action);
bool program_step_reads_live_state(const ProgramStep& step);
std::expected<std::vector<ProgramSourceLine>, std::string> read_program_source(std::string_view text);

}
