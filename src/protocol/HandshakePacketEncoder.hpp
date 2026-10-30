// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/HandshakePacket.hpp"
#include "protocol/HandshakePacketEncodeError.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, HandshakePacketEncodeError> encode_handshake_packet(const HandshakePacket& handshake_packet);

}
