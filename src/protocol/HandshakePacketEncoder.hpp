// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/HandshakePacket.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

enum class HandshakePacketEncodeError { ServerAddressTooLong, InvalidIntent };

std::expected<std::vector<std::byte>, HandshakePacketEncodeError> encode_handshake_packet(const HandshakePacket& handshake_packet);

}
