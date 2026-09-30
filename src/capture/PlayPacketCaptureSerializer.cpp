#include "capture/PlayPacketCaptureSerializer.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace m1tmc {

using nlohmann::ordered_json;
using std::string;
using std::string_view;

namespace {

string_view get_capture_direction_name(PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return "client_to_server";
    }

    return "server_to_client";
}

}

string serialize_play_packet_observation_json(const PlayPacketObservation& observation) {
    ordered_json record;

    record["direction"] = get_capture_direction_name(observation.context.direction);
    record["id"] = observation.identifier;

    if (observation.name) {
        record["name"] = *observation.name;
    } else {
        record["name"] = nullptr;
    }

    record["payload_size"] = observation.payload.size();

    return record.dump();
}

}
