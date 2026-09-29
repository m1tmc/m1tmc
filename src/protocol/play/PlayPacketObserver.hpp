#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"
#include "protocol/play/PlayPacketObservation.hpp"

namespace m1tmc {

PlayPacketObservation make_play_packet_observation(
    MinecraftPacket packet,
    PacketDirection direction
);

}
