// SPDX-License-Identifier: MPL-2.0

#include "codec/VarInt.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::min;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::to_integer;
using std::uint32_t;
using std::uint8_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t BITS_PER_VARINT_BYTE = 7;
constexpr uint32_t VARINT_DATA_MASK = 0x7F;
constexpr uint32_t VARINT_CONTINUATION_MASK = 0x80;

template<class Decoded, class Unsigned>
expected<optional<Decoded>, VarIntError> decode_variable(span<const byte> encoded_data) {
    constexpr size_t bits = std::numeric_limits<Unsigned>::digits;
    constexpr size_t maximum_bytes = (bits + BITS_PER_VARINT_BYTE - 1) / BITS_PER_VARINT_BYTE;
    constexpr auto final_mask = std::numeric_limits<Unsigned>::max() >> ((maximum_bytes - 1) * BITS_PER_VARINT_BYTE);

    Unsigned decoded_value = 0;
    const size_t byte_count = min(encoded_data.size(), maximum_bytes);

    for (size_t byte_index = 0; byte_index < byte_count; ++byte_index) {
        const uint32_t current_byte = to_integer<uint32_t>(encoded_data[byte_index]);
        const uint32_t data_bits = current_byte & VARINT_DATA_MASK;
        const bool last_allowed_byte = byte_index == maximum_bytes - 1;

        if (last_allowed_byte && data_bits > final_mask) {
            return unexpected(VarIntError::TooLong);
        }

        decoded_value |= static_cast<Unsigned>(data_bits) << (byte_index * BITS_PER_VARINT_BYTE);

        if ((current_byte & VARINT_CONTINUATION_MASK) == 0) {
            return Decoded{std::bit_cast<decltype(Decoded::value)>(decoded_value), byte_index + 1};
        }
    }

    if (encoded_data.size() >= maximum_bytes) {
        return unexpected(VarIntError::TooLong);
    }

    return nullopt;
}

vector<byte> encode_variable(std::uint64_t remaining_value) {
    vector<byte> encoded_data;

    do {
        uint8_t current_byte = static_cast<uint8_t>(remaining_value & VARINT_DATA_MASK);
        remaining_value >>= BITS_PER_VARINT_BYTE;

        if (remaining_value != 0) {
            current_byte = static_cast<uint8_t>(current_byte | VARINT_CONTINUATION_MASK);
        }

        encoded_data.push_back(static_cast<byte>(current_byte));
    } while (remaining_value != 0);

    return encoded_data;
}

}

expected<optional<DecodedVarInt>, VarIntError> decode_varint(span<const byte> encoded_data) {
    return decode_variable<DecodedVarInt, uint32_t>(encoded_data);
}

expected<optional<DecodedVarLong>, VarIntError> decode_varlong(span<const byte> encoded_data) {
    return decode_variable<DecodedVarLong, std::uint64_t>(encoded_data);
}

vector<byte> encode_varint(int32_t value) {
    return encode_variable(static_cast<uint32_t>(value));
}

vector<byte> encode_varlong(std::int64_t value) {
    return encode_variable(static_cast<std::uint64_t>(value));
}

}
