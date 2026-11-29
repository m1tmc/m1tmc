// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <string_view>

namespace m1tmc {

inline bool valid_fingerprint_channel(std::string_view value) {
    if (value.empty()) {
        return false;
    }

    const auto colon = value.find(':');

    if (colon == 0 || colon == value.size() - 1) {
        return false;
    }

    for (std::size_t index = 0; index < value.size(); ++index) {
        const char character = value[index];
        const bool letter = character >= 'a' && character <= 'z';
        const bool digit = character >= '0' && character <= '9';

        if (letter || digit || character == '_' || character == '-' || character == '.') {
            continue;
        }

        if (character == ':' && index == colon) {
            continue;
        }

        if (character == '/' && (colon == std::string_view::npos || index > colon)) {
            continue;
        }

        return false;
    }

    return true;
}

}
