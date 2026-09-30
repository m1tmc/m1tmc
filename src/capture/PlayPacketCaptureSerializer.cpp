#include "capture/PlayPacketCaptureSerializer.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace m1tmc {

using nlohmann::ordered_json;
using std::byte;
using std::string;
using std::string_view;
using std::to_integer;

namespace {

constexpr char HEX_DIGITS[] = "0123456789abcdef";

string_view get_capture_direction_name(PacketDirection direction) {
    if (direction == PacketDirection::ClientToServer) {
        return "client_to_server";
    }

    return "server_to_client";
}

string encode_hex(const std::vector<byte>& data) {
    string encoded;
    encoded.reserve(data.size() * 2);

    for (const byte value : data) {
        const unsigned int byte_value = to_integer<unsigned int>(value);
        encoded.push_back(HEX_DIGITS[(byte_value >> 4) & 0x0F]);
        encoded.push_back(HEX_DIGITS[byte_value & 0x0F]);
    }

    return encoded;
}

}

string serialize_play_packet_observation_json(const PlayPacketObservation& observation) {
    ordered_json record;

    record["direction"] = get_capture_direction_name(observation.direction);
    record["id"] = observation.identifier;

    if (observation.name) {
        record["name"] = *observation.name;
    } else {
        record["name"] = nullptr;
    }

    record["payload_size"] = observation.payload.size();
    record["payload_hex"] = encode_hex(observation.payload);

    return record.dump();
}

}
