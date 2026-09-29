#include "protocol/play/PlayPacketObserver.hpp"

#include "protocol/play/PlayPacketName.hpp"

#include <utility>

namespace m1tmc {

using std::move;

PlayPacketObservation make_play_packet_observation(
    MinecraftPacket packet,
    PacketDirection direction
) {
    const auto packet_name = get_play_packet_name(packet.identifier, direction);

    return PlayPacketObservation{
        direction,
        packet.identifier,
        packet_name,
        move(packet.payload)
    };
}

}
