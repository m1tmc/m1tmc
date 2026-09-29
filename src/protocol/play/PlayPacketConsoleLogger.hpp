#pragma once

#include "protocol/play/PlayPacketObservation.hpp"
#include "transport/PlayLogMode.hpp"

namespace m1tmc {

void log_play_packet_observation(
    const PlayPacketObservation& observation,
    PlayLogMode log_mode
);

}
