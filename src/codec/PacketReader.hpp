#pragma once

#include "codec/PacketReaderError.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace m1tmc {

class PacketReader {
public:
    explicit PacketReader(std::span<const std::byte> packet_data);

    std::expected<std::int32_t, PacketReaderError> read_varint();
    std::expected<std::string, PacketReaderError> read_string(std::size_t maximum_byte_count);
    std::expected<std::uint16_t, PacketReaderError> read_unsigned_short();
    std::expected<std::int64_t, PacketReaderError> read_signed_64_bit_integer();
    bool has_remaining_data() const;

private:
    std::span<const std::byte> packet_data;
    std::size_t current_position = 0;
};

}
