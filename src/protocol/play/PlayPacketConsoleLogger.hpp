#pragma once

#include "protocol/PacketContext.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/play/PlayPacketObservation.hpp"
#include "transport/PlayLogMode.hpp"

namespace m1tmc {

void log_play_packet_event(const PlayPacketEvent& event, PlayLogMode log_mode);
void log_play_packet_observation(const PlayPacketObservation& observation, PlayLogMode log_mode);

}
