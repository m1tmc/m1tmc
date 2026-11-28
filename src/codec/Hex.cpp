// SPDX-License-Identifier: MPL-2.0

#include "codec/Hex.hpp"

namespace m1tmc {

using std::byte;
using std::expected;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::unexpected;
using std::vector;

int hexadecimal_digit(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }

    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }

    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }

    return -1;
}

void append_hex(string& text, span<const byte> bytes) {
    constexpr string_view digits = "0123456789abcdef";

    text.reserve(text.size() + bytes.size() * 2);

    for (byte item : bytes) {
        const auto value = to_integer<unsigned int>(item);
        text.push_back(digits[value >> 4]);
        text.push_back(digits[value & 15]);
    }
}

expected<vector<byte>, string> decode_hex(string_view text, size_t maximum_bytes, bool allow_whitespace) {
    vector<byte> bytes;
    int high = -1;

    for (char character : text) {
        if (allow_whitespace &&
            (character == ' ' || character == '\t' || character == '\r' || character == '\n')) {
            continue;
        }

        const int digit = hexadecimal_digit(character);

        if (digit < 0) {
            return unexpected("Payload contains an invalid hexadecimal digit.");
        }

        if (high < 0) {
            high = digit;
            continue;
        }

        if (bytes.size() == maximum_bytes) {
            return unexpected("Hex payload exceeds its byte limit.");
        }

        bytes.push_back(static_cast<byte>(high * 16 + digit));
        high = -1;
    }

    if (high >= 0) {
        return unexpected("Payload must contain complete hexadecimal byte pairs.");
    }

    return bytes;
}

}
