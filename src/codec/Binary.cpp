// SPDX-License-Identifier: MPL-2.0

#include "codec/Binary.hpp"

#include "codec/Hex.hpp"

#include <charconv>
#include <limits>

namespace m1tmc {

using std::byte;
using std::errc;
using std::expected;
using std::from_chars;
using std::numeric_limits;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

constexpr size_t UUID_TEXT_CHARACTERS = 36;

expected<uint64_t, string> parse_integer_bits(string_view text, size_t bits, bool signed_value) {
    if (text.empty() || bits == 0 || bits > 64) {
        return unexpected("Expected an integer.");
    }

    const bool negative = text.front() == '-';

    if (negative) {
        text.remove_prefix(1);
    }

    if (negative && !signed_value) {
        return unexpected("This field requires an unsigned integer.");
    }

    int base = 10;

    if (text.starts_with("0x") || text.starts_with("0X")) {
        base = 16;
        text.remove_prefix(2);
    }

    uint64_t magnitude = 0;
    const auto parsed = from_chars(text.data(), text.data() + text.size(), magnitude, base);

    if (text.empty() || parsed.ec != errc{} || parsed.ptr != text.data() + text.size()) {
        return unexpected("Expected a decimal or 0x-prefixed integer within the field range.");
    }

    uint64_t maximum;

    if (signed_value) {
        maximum = uint64_t{1} << (bits - 1);

        if (!negative) {
            --maximum;
        }
    } else if (bits == 64) {
        maximum = numeric_limits<uint64_t>::max();
    } else {
        maximum = (uint64_t{1} << bits) - 1;
    }

    if (magnitude > maximum) {
        return unexpected("Integer is outside the field range.");
    }

    if (negative) {
        return uint64_t{0} - magnitude;
    }

    return magnitude;
}

void append_fixed_bytes(vector<byte>& bytes, uint64_t value, size_t count) {
    for (size_t remaining = count; remaining > 0; --remaining) {
        const size_t shift = (remaining - 1) * 8;
        bytes.push_back(static_cast<byte>((value >> shift) & 255));
    }
}

uint64_t sign_extend(uint64_t value, size_t bits) {
    if (bits < 64 && (value & (uint64_t{1} << (bits - 1)))) {
        value |= ~uint64_t{0} << bits;
    }

    return value;
}

uint64_t fixed_bits(std::span<const byte> bytes) {
    uint64_t value = 0;

    for (const auto item : bytes) {
        value = (value << 8) | std::to_integer<unsigned int>(item);
    }

    return value;
}

expected<vector<byte>, string> encode_uuid_value(string_view value) {
    if (value.size() != UUID_TEXT_CHARACTERS) {
        return unexpected("Use a UUID in 8-4-4-4-12 hexadecimal format.");
    }

    vector<byte> bytes;

    for (size_t position = 0; position < value.size();) {
        if (position == 8 || position == 13 || position == 18 || position == 23) {
            if (value[position++] != '-') {
                return unexpected("Invalid UUID separator.");
            }

            continue;
        }

        unsigned int number = 0;
        const char* start = value.data() + position;
        const auto parsed = from_chars(start, start + 2, number, 16);

        if (parsed.ec != errc{} || parsed.ptr != start + 2) {
            return unexpected("Invalid UUID hexadecimal digits.");
        }

        bytes.push_back(static_cast<byte>(number));
        position += 2;
    }

    return bytes;
}

string uuid_text(std::span<const byte, 16> bytes) {
    string raw;
    append_hex(raw, bytes);

    return raw.substr(0, 8) + "-" + raw.substr(8, 4) + "-" + raw.substr(12, 4) + "-" + raw.substr(16, 4) + "-" + raw.substr(20);
}

}
