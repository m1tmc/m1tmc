#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"
#include "protocol/play/PlayPacketObservation.hpp"

namespace m1tmc {

PlayPacketObservation make_play_packet_observation(MinecraftPacket packet, const PacketContext& context);

}
