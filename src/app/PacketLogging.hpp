// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

namespace m1tmc {

enum class PlayLogMode { All, Important, None };

bool should_log_play_packet(std::int32_t identifier, const PacketContext& context, PlayLogMode mode);
void log_play_packet_event(const PlayPacketEvent& event, PlayLogMode mode);

}
