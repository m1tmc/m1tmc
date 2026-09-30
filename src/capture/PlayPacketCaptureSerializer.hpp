#pragma once

#include "protocol/play/PlayPacketObservation.hpp"

#include <string>

namespace m1tmc {

std::string serialize_play_packet_observation_json(
    const PlayPacketObservation& observation
);

}
