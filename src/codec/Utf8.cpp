// SPDX-License-Identifier: MPL-2.0

#include "codec/Utf8.hpp"

#include <cstdint>

namespace m1tmc {

using std::byte;
using std::size_t;
using std::span;
using std::to_integer;
using std::uint32_t;

std::optional<char32_t> next_utf8(span<const byte> bytes, size_t& position) {
    if (position >= bytes.size()) {
        return {};
    }

    const unsigned int lead = to_integer<unsigned int>(bytes[position++]);

    if (lead < 128) {
        return lead;
    }

    size_t continuation_count = 0;

    if (lead >= 0xc2 && lead <= 0xdf) {
        continuation_count = 1;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        continuation_count = 2;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        continuation_count = 3;
    }

    if (continuation_count == 0 || continuation_count > bytes.size() - position) {
        return {};
    }

    uint32_t codepoint = lead & (0x7f >> continuation_count);

    for (size_t index = 0; index < continuation_count; ++index) {
        const unsigned int next = to_integer<unsigned int>(bytes[position++]);

        if ((next & 0xc0) != 0x80) {
            return {};
        }

        codepoint = (codepoint << 6) | (next & 0x3f);
    }

    if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
        return {};
    }

    if ((continuation_count == 2 && codepoint < 0x800) || (continuation_count == 3 && codepoint < 0x10000)) {
        return {};
    }

    return codepoint;
}

bool valid_utf8(span<const byte> bytes) {
    size_t position = 0;

    while (position < bytes.size()) {
        if (!next_utf8(bytes, position)) {
            return false;
        }
    }

    return true;
}

}
