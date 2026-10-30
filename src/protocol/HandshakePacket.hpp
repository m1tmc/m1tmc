// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/HandshakeIntent.hpp"

#include <cstdint>
#include <string>

namespace m1tmc {

inline constexpr std::int32_t HANDSHAKE_PACKET_IDENTIFIER = 0x00;

struct HandshakePacket {
    std::int32_t protocol_version;
    std::string server_address;
    std::uint16_t server_port;
    HandshakeIntent intent;
};

}
