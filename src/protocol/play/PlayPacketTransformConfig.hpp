#pragma once

#include "protocol/play/DifficultyPacket.hpp"

#include <cstdint>
#include <optional>

namespace m1tmc {

struct PlayPacketTransformConfig {
    std::optional<Difficulty> forced_difficulty;
    std::optional<std::uint16_t> forced_held_item_slot;
};

}
