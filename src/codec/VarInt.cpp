#include "codec/VarInt.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::to_integer;
using std::uint32_t;
using std::unexpected;
using std::uint8_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_VARINT_BYTE_COUNT = 5;
constexpr uint32_t VARINT_DATA_MASK = 0x7F;
constexpr uint32_t VARINT_CONTINUATION_MASK = 0x80;
constexpr uint32_t FINAL_VARINT_BYTE_ALLOWED_MASK = 0x0F;

}

expected<optional<DecodedVarInt>, VarIntError> decode_varint(span<const byte> encoded_data) {
    uint32_t decoded_value = 0;

    for (size_t byte_index = 0; byte_index < encoded_data.size() && byte_index < MAXIMUM_VARINT_BYTE_COUNT; ++byte_index) {
        const uint32_t current_byte = to_integer<uint32_t>(encoded_data[byte_index]);

        if (byte_index == MAXIMUM_VARINT_BYTE_COUNT - 1 && (current_byte & VARINT_DATA_MASK) > FINAL_VARINT_BYTE_ALLOWED_MASK) {
            return unexpected(VarIntError::TooLong);
        }

        decoded_value |= (current_byte & VARINT_DATA_MASK) << (byte_index * 7);

        if ((current_byte & VARINT_CONTINUATION_MASK) == 0) {
            return DecodedVarInt{static_cast<int32_t>(decoded_value), byte_index + 1};
        }
    }

    if (encoded_data.size() >= MAXIMUM_VARINT_BYTE_COUNT) {
        return unexpected(VarIntError::TooLong);
    }

    return nullopt;
}

vector<byte> encode_varint(int32_t value) {
    uint32_t remaining_value = static_cast<uint32_t>(value);
    vector<byte> encoded_data;

    do {
        uint8_t current_byte = static_cast<uint8_t>(remaining_value & VARINT_DATA_MASK);
        remaining_value >>= 7;

        if (remaining_value != 0) {
            current_byte = static_cast<uint8_t>(current_byte | VARINT_CONTINUATION_MASK);
        }

        encoded_data.push_back(static_cast<byte>(current_byte));
    } while (remaining_value != 0);

    return encoded_data;
}

}
