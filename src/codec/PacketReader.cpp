// SPDX-License-Identifier: MPL-2.0

#include "codec/PacketReader.hpp"

#include "codec/VarInt.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

namespace m1tmc {

using std::bit_cast;
using std::byte;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::size_t;
using std::span;
using std::string;
using std::to_integer;
using std::uint16_t;
using std::uint64_t;
using std::uint8_t;
using std::unexpected;
using std::vector;

PacketReader::PacketReader(span<const byte> packet_data) : packet_data(packet_data) {
}

expected<int32_t, PacketReaderError> PacketReader::read_varint() {
    const auto decoded_result = decode_varint(packet_data.subspan(current_position));

    if (!decoded_result) {
        return unexpected(PacketReaderError::MalformedVarInt);
    }

    if (!decoded_result->has_value()) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    const DecodedVarInt decoded_value = **decoded_result;
    current_position += decoded_value.encoded_byte_count;

    return decoded_value.value;
}

expected<string, PacketReaderError> PacketReader::read_string(size_t maximum_byte_count) {
    const auto length_result = read_varint();

    if (!length_result) {
        return unexpected(length_result.error());
    }

    if (*length_result < 0) {
        return unexpected(PacketReaderError::NegativeStringLength);
    }

    const size_t string_byte_count = static_cast<size_t>(*length_result);

    if (string_byte_count > maximum_byte_count) {
        return unexpected(PacketReaderError::StringTooLong);
    }

    if (packet_data.size() - current_position < string_byte_count) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    const char* string_data = reinterpret_cast<const char*>(packet_data.data() + current_position);
    string decoded_string(string_data, string_byte_count);
    current_position += string_byte_count;

    return decoded_string;
}

expected<uint16_t, PacketReaderError> PacketReader::read_unsigned_short() {
    if (packet_data.size() - current_position < 2) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    const uint16_t most_significant_byte = to_integer<uint8_t>(packet_data[current_position]);
    const uint16_t least_significant_byte = to_integer<uint8_t>(packet_data[current_position + 1]);
    current_position += 2;

    return static_cast<uint16_t>((most_significant_byte << 8) | least_significant_byte);
}

expected<int64_t, PacketReaderError> PacketReader::read_signed_64_bit_integer() {
    if (packet_data.size() - current_position < 8) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    uint64_t encoded_value = 0;

    for (size_t byte_offset = 0; byte_offset < 8; ++byte_offset) {
        encoded_value = (encoded_value << 8) | to_integer<uint8_t>(packet_data[current_position + byte_offset]);
    }

    current_position += 8;

    return bit_cast<int64_t>(encoded_value);
}

expected<bool, PacketReaderError> PacketReader::read_boolean() {
    if (packet_data.size() - current_position < 1) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    const uint8_t encoded_value = to_integer<uint8_t>(packet_data[current_position]);
    ++current_position;

    if (encoded_value == 0) {
        return false;
    }

    if (encoded_value == 1) {
        return true;
    }

    return unexpected(PacketReaderError::InvalidBoolean);
}

expected<vector<byte>, PacketReaderError> PacketReader::read_bytes(size_t byte_count) {
    const auto bytes = read_span(byte_count);

    if (!bytes) {
        return unexpected(bytes.error());
    }

    return vector<byte>(bytes->begin(), bytes->end());
}

expected<vector<byte>, PacketReaderError> PacketReader::read_byte_array(size_t maximum_byte_count) {
    const auto length_result = read_varint();

    if (!length_result) {
        return unexpected(length_result.error());
    }

    if (*length_result < 0) {
        return unexpected(PacketReaderError::NegativeByteArrayLength);
    }

    const size_t byte_count = static_cast<size_t>(*length_result);

    if (byte_count > maximum_byte_count) {
        return unexpected(PacketReaderError::ByteArrayTooLong);
    }

    return read_bytes(byte_count);
}

expected<span<const byte>, PacketReaderError> PacketReader::read_span(size_t byte_count) {
    if (packet_data.size() - current_position < byte_count) {
        return unexpected(PacketReaderError::UnexpectedEndOfData);
    }

    const auto result = packet_data.subspan(current_position, byte_count);
    current_position += byte_count;

    return result;
}

span<const byte> PacketReader::remaining() const {
    return packet_data.subspan(current_position);
}

bool PacketReader::has_remaining_data() const {
    return current_position < packet_data.size();
}

}
