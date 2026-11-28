// SPDX-License-Identifier: MPL-2.0

#include "control/PacketHex.hpp"

#include "codec/Hex.hpp"

namespace m1tmc {

using std::byte;
using std::expected;
using std::span;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

string encode_packet_hex(span<const byte> payload) {
    string text;
    append_hex(text, payload);

    return text;
}

expected<vector<byte>, string> parse_packet_hex(string_view text) {
    constexpr std::size_t maximum_characters = 262144;
    constexpr std::size_t maximum_bytes = 65536;

    if (text.size() > maximum_characters) {
        return unexpected("Hex input is too large.");
    }

    if (text == "-") {
        return vector<byte>{};
    }

    return decode_hex(text, maximum_bytes, true);
}

}
