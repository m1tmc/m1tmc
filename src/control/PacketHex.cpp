#include "control/PacketHex.hpp"

namespace m1tmc {

using std::byte;
using std::expected;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::unexpected;
using std::vector;

string encode_packet_hex(span<const byte> payload) {
    constexpr char digits[] = "0123456789abcdef";
    string text;
    text.reserve(payload.size() * 2);
    for (const auto value : payload) {
        text.push_back(digits[to_integer<unsigned int>(value) >> 4]);
        text.push_back(digits[to_integer<unsigned int>(value) & 15]);
    }
    return text;
}

expected<vector<byte>, string> parse_packet_hex(string_view text) {
    if (text.size() > 262144) return unexpected("Hex input is too large.");
    if (text == "-") return vector<byte>{};
    vector<byte> payload;
    int high = -1;
    for (const auto value : text) {
        if (value == ' ' || value == '\t' || value == '\r' || value == '\n') continue;
        int digit = -1;
        if (value >= '0' && value <= '9') digit = value - '0';
        else if (value >= 'a' && value <= 'f') digit = value - 'a' + 10;
        else if (value >= 'A' && value <= 'F') digit = value - 'A' + 10;
        if (digit < 0) return unexpected("Payload contains an invalid hexadecimal digit.");
        if (high < 0) high = digit;
        else {
            if (payload.size() == 65536) return unexpected("Held edits are limited to 64 KiB.");
            payload.push_back(static_cast<byte>(high * 16 + digit));
            high = -1;
        }
    }
    if (high >= 0) return unexpected("Payload must contain complete hexadecimal byte pairs.");
    return payload;
}

}
