#pragma once

#include "protocol/PacketDirection.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace m1tmc {

std::optional<std::string_view> get_play_packet_name(
    std::int32_t packet_identifier,
    PacketDirection direction
);

}
