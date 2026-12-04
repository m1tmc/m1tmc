// SPDX-License-Identifier: MPL-2.0

#include "codec/FloatParsing.hpp"

#include <fast_float/fast_float.h>

namespace m1tmc {

std::from_chars_result parse_float(const char* first, const char* last, float& value) noexcept {
    float parsed_value = 0;
    const auto result = fast_float::from_chars(first, last, parsed_value);

    if (result.ec == std::errc{}) {
        value = parsed_value;
    }

    return {result.ptr, result.ec};
}

std::from_chars_result parse_float(const char* first, const char* last, double& value) noexcept {
    double parsed_value = 0;
    const auto result = fast_float::from_chars(first, last, parsed_value);

    if (result.ec == std::errc{}) {
        value = parsed_value;
    }

    return {result.ptr, result.ec};
}

}
