#pragma once

#include "protocol/login/EncryptionResponsePacket.hpp"
#include "protocol/login/LoginPacketEncodeError.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, LoginPacketEncodeError> encode_encryption_response_packet(
    const EncryptionResponsePacket& encryption_response_packet
);

}
