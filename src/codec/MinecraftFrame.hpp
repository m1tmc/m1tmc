#pragma once

#include <cstddef>
#include <vector>

namespace m1tmc {

struct MinecraftFrame {
    std::vector<std::byte> packet_data;
};

}
