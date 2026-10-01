#pragma once

#include "events/PlayPacketEvent.hpp"

#include <string>

namespace m1tmc {

std::string serialize_play_packet_event_json(const PlayPacketEvent& event);

}
