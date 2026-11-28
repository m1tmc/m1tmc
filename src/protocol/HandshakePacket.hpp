// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace m1tmc {

enum class HandshakeIntent { Status, Login, Transfer };

struct HandshakePacket {
    std::int32_t protocol_version;
    std::string server_address;
    std::uint16_t server_port;
    HandshakeIntent intent;
};

inline constexpr std::int32_t HANDSHAKE_PACKET_IDENTIFIER = 0x00;
inline constexpr std::int32_t HANDSHAKE_STATUS_INTENT_IDENTIFIER = 1;
inline constexpr std::int32_t HANDSHAKE_LOGIN_INTENT_IDENTIFIER = 2;
inline constexpr std::int32_t HANDSHAKE_TRANSFER_INTENT_IDENTIFIER = 3;
inline constexpr std::size_t MAXIMUM_HANDSHAKE_SERVER_ADDRESS_ENCODED_BYTE_COUNT = 1'020;

}
