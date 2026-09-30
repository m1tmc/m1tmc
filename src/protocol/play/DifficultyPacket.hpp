#pragma once

#include <cstdint>

namespace m1tmc {

enum class Difficulty : std::int32_t {
    Peaceful = 0,
    Easy = 1,
    Normal = 2,
    Hard = 3
};

struct DifficultyPacket {
    Difficulty difficulty;
    bool locked;
};

}
