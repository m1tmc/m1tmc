#pragma once

#include <array>
#include <cstddef>
#include <string>

namespace m1tmc {

struct LoginStartPacket {
    std::string username;
    std::array<std::byte, 16> player_uuid;
};

}
