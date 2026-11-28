// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace m1tmc {

enum class PacketReaderError {
    UnexpectedEndOfData,
    MalformedVarInt,
    NegativeStringLength,
    StringTooLong,
    NegativeByteArrayLength,
    ByteArrayTooLong,
    InvalidBoolean
};

class PacketReader {
public:
    explicit PacketReader(std::span<const std::byte> packet_data);

    std::expected<std::int32_t, PacketReaderError> read_varint();
    std::expected<std::string, PacketReaderError> read_string(std::size_t maximum_byte_count);
    std::expected<std::uint16_t, PacketReaderError> read_unsigned_short();
    std::expected<std::int64_t, PacketReaderError> read_signed_64_bit_integer();
    std::expected<bool, PacketReaderError> read_boolean();

    std::expected<std::vector<std::byte>, PacketReaderError> read_bytes(std::size_t byte_count);
    std::expected<std::vector<std::byte>, PacketReaderError> read_byte_array(std::size_t maximum_byte_count);
    std::expected<std::span<const std::byte>, PacketReaderError> read_span(std::size_t byte_count);

    std::span<const std::byte> remaining() const;
    bool has_remaining_data() const;

private:
    std::span<const std::byte> packet_data;
    std::size_t current_position = 0;
};

}
