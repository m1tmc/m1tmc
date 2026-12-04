// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <charconv>

namespace m1tmc {

std::from_chars_result parse_float(const char* first, const char* last, float& value) noexcept;
std::from_chars_result parse_float(const char* first, const char* last, double& value) noexcept;

}
