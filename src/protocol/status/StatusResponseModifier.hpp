#pragma once

#include "protocol/status/StatusResponseModificationError.hpp"
#include "protocol/status/StatusResponsePacket.hpp"

#include <expected>
#include <string_view>

namespace m1tmc {

std::expected<StatusResponsePacket, StatusResponseModificationError> replace_status_response_description(const StatusResponsePacket& status_response_packet, std::string_view replacement_description);

}
