// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/PlayPacketCaptureOptions.hpp"
#include "events/PlayPacketEvent.hpp"

#include <string>

namespace m1tmc {

std::string serialize_play_packet_event_json(
    const PlayPacketEvent& event, CapturePayloadMode payload_mode = CapturePayloadMode::Full, std::uint64_t additional_dropped_events = 0);

}
