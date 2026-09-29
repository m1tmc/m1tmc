#pragma once

#include "protocol/PacketDirection.hpp"
#include "transport/PlayLogMode.hpp"

#include <cstdint>

namespace m1tmc {

bool should_log_play_packet(
    std::int32_t packet_identifier,
    PacketDirection direction,
    PlayLogMode log_mode
);

}
