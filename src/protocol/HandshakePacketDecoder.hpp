// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/HandshakePacket.hpp"
#include "protocol/HandshakePacketDecodeError.hpp"

#include <cstddef>
#include <expected>
#include <span>

namespace m1tmc {

std::expected<HandshakePacket, HandshakePacketDecodeError> decode_handshake_packet(std::span<const std::byte> packet_data);

}
