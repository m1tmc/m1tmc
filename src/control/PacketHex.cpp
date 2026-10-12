#include "control/PacketHex.hpp"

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

namespace {

constexpr size_t MAXIMUM_HEX_CHARACTERS = 262144;
constexpr size_t MAXIMUM_PAYLOAD_BYTES = 65536;
constexpr char HEX_DIGITS[] = "0123456789abcdef";

}

string encode_packet_hex(span<const byte> payload) {
    string text;
    text.reserve(payload.size() * 2);
    for (byte item : payload) {
        const unsigned int value = to_integer<unsigned int>(item);
        text.push_back(HEX_DIGITS[value >> 4]);
        text.push_back(HEX_DIGITS[value & 15]);
    }
    return text;
}

expected<vector<byte>, string> parse_packet_hex(string_view text) {
    if (text.size() > MAXIMUM_HEX_CHARACTERS) {
        return unexpected("Hex input is too large.");
    }
    if (text == "-") {
        return vector<byte>{};
    }

    vector<byte> payload;
    int high_nibble = -1;
    for (char character : text) {
        if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
            continue;
        }
        int digit = -1;
        if (character >= '0' && character <= '9') {
            digit = character - '0';
        } else if (character >= 'a' && character <= 'f') {
            digit = character - 'a' + 10;
        } else if (character >= 'A' && character <= 'F') {
            digit = character - 'A' + 10;
        }
        if (digit < 0) {
            return unexpected("Payload contains an invalid hexadecimal digit.");
        }
        if (high_nibble < 0) {
            high_nibble = digit;
            continue;
        }
        if (payload.size() == MAXIMUM_PAYLOAD_BYTES) {
            return unexpected("Held edits are limited to 64 KiB.");
        }
        payload.push_back(static_cast<byte>(high_nibble * 16 + digit));
        high_nibble = -1;
    }
    if (high_nibble >= 0) {
        return unexpected("Payload must contain complete hexadecimal byte pairs.");
    }
    return payload;
}

}
