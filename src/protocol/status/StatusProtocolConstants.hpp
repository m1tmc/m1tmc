#pragma once

#include <cstddef>
#include <cstdint>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_STATUS_RESPONSE_BYTE_COUNT = 131'068;
inline constexpr std::int32_t STATUS_INFORMATION_PACKET_IDENTIFIER = 0x00;
inline constexpr std::int32_t STATUS_PING_PACKET_IDENTIFIER = 0x01;

}
