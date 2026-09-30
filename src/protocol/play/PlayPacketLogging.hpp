#pragma once

#include "protocol/PacketContext.hpp"
#include "transport/PlayLogMode.hpp"

#include <cstdint>

namespace m1tmc {

bool should_log_play_packet(std::int32_t packet_identifier, const PacketContext& context, PlayLogMode log_mode);

}
