#pragma once

#include "protocol/status/StatusPacketEncodeError.hpp"
#include "protocol/status/StatusResponsePacket.hpp"

#include <cstddef>
#include <expected>
#include <vector>

namespace m1tmc {

std::expected<std::vector<std::byte>, StatusPacketEncodeError> encode_status_response_packet(const StatusResponsePacket& status_response_packet);

}
