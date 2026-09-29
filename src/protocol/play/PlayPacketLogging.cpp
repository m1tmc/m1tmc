#include "protocol/play/PlayPacketLogging.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <cstdint>
#include <string_view>

namespace m1tmc {

using std::int32_t;
using std::string_view;

namespace {

bool is_noisy_play_packet(string_view packet_name) {
    return
        packet_name == "bundle_delimiter" ||
        packet_name == "map_chunk" ||
        packet_name == "rel_entity_move" ||
        packet_name == "entity_move_look" ||
        packet_name == "entity_look" ||
        packet_name == "entity_head_rotation" ||
        packet_name == "entity_velocity" ||
        packet_name == "entity_metadata" ||
        packet_name == "sync_entity_position" ||
        packet_name == "tick_end" ||
        packet_name == "position" ||
        packet_name == "position_look" ||
        packet_name == "look" ||
        packet_name == "flying" ||
        packet_name == "vehicle_move" ||
        packet_name == "player_input" ||
        packet_name == "update_time";
}

}

bool should_log_play_packet(
    int32_t packet_identifier,
    PacketDirection direction,
    PlayLogMode log_mode
) {
    if (log_mode == PlayLogMode::All) {
        return true;
    }

    if (log_mode == PlayLogMode::None) {
        return false;
    }

    const auto packet_name = get_play_packet_name(packet_identifier, direction);

    if (!packet_name) {
        return true;
    }

    return !is_noisy_play_packet(*packet_name);
}

}
