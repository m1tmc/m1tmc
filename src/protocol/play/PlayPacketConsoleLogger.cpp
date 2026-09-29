#include "protocol/play/PlayPacketConsoleLogger.hpp"

#include "protocol/play/PlayPacketLogging.hpp"

#include <iostream>
#include <string_view>
#include <syncstream>

namespace m1tmc {

using std::cout;
using std::osyncstream;
using std::string_view;

namespace {

string_view get_direction_name(PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return "Client -> server";
    }

    return "Server -> client";
}

}

void log_play_packet_observation(
    const PlayPacketObservation& observation,
    PlayLogMode log_mode
) {
    if (!should_log_play_packet(
            observation.identifier,
            observation.direction,
            log_mode)) {
        return;
    }

    osyncstream output(cout);

    output << get_direction_name(observation.direction) << " PLAY packet\n";

    if (observation.name) {
        output << "  Name:    " << *observation.name << '\n';
    } else {
        output << "  Name:    unknown\n";
    }

    output
        << "  ID:      " << observation.identifier << '\n'
        << "  Payload: " << observation.payload.size() << " bytes\n";
}

}
