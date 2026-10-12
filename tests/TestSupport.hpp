#pragma once

#include "codec/VarInt.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc::test {

using std::byte;
using std::int32_t;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

inline void require(bool condition, string_view message) {
    if (!condition) {
        throw runtime_error(string(message));
    }
}

inline vector<byte> packet_bytes(string_view text) {
    vector<byte> bytes;
    for (unsigned char character : text) {
        bytes.push_back(static_cast<byte>(character));
    }
    return bytes;
}

inline void append_big_endian(vector<byte>& bytes, uint64_t value, size_t byte_count) {
    for (size_t remaining = byte_count; remaining > 0; --remaining) {
        bytes.push_back(static_cast<byte>(value >> ((remaining - 1) * 8)));
    }
}

inline vector<byte> encode_minecraft_string(string_view value) {
    auto bytes = encode_varint(static_cast<int32_t>(value.size()));
    const auto text = packet_bytes(value);
    bytes.insert(bytes.end(), text.begin(), text.end());
    return bytes;
}

inline void append_nbt_text(vector<byte>& bytes, string_view value) {
    append_big_endian(bytes, value.size(), 2);
    const auto text = packet_bytes(value);
    bytes.insert(bytes.end(), text.begin(), text.end());
}

inline void append_nbt_tag(vector<byte>& bytes, unsigned int type, string_view name) {
    bytes.push_back(static_cast<byte>(type));
    if (type != NBT_TAG_END) {
        append_nbt_text(bytes, name);
    }
}

}
