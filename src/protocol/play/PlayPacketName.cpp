#include "protocol/play/PlayPacketName.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <cstddef>

namespace m1tmc {

using std::int32_t;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string_view;
using v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using v772::SERVERBOUND_PLAY_PACKET_NAMES;
using v772::supports_play_context;

optional<string_view> get_play_packet_name(int32_t packet_identifier, const PacketContext& context) {
    if (!supports_play_context(context) || packet_identifier < 0) {
        return nullopt;
    }

    const size_t index = static_cast<size_t>(packet_identifier);
    if (context.direction == PacketDirection::ServerToClient) {
        if (index >= CLIENTBOUND_PLAY_PACKET_NAMES.size()) {
            return nullopt;
        }
        return CLIENTBOUND_PLAY_PACKET_NAMES[index];
    }

    if (index >= SERVERBOUND_PLAY_PACKET_NAMES.size()) {
        return nullopt;
    }
    return SERVERBOUND_PLAY_PACKET_NAMES[index];
}

}
