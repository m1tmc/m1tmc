#pragma once

#include "protocol/PacketDirection.hpp"
#include "events/PlayPacketEvent.hpp"
#include "protocol/play/PlayPacketObservation.hpp"
#include "protocol/play/TypedPlayPacket.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"
#include "transport/PlayLogMode.hpp"

namespace m1tmc {

void log_play_packet_event(const PlayPacketEvent& event, PlayLogMode log_mode);
void log_play_packet_observation(const PlayPacketObservation& observation, PlayLogMode log_mode);
void log_play_packet_transform(const PlayPacketTransformResult& result, PacketDirection direction);
void log_typed_play_packet(const TypedPlayPacket& packet, PacketDirection direction);

}
