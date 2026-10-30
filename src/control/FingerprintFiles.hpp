// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <ostream>
#include <span>
#include <string_view>

namespace m1tmc {

int run_fingerprint_inspection(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);
int run_fingerprint_comparison(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);

}
