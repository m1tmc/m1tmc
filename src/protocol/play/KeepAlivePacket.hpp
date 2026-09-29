#pragma once

#include <cstdint>

namespace m1tmc {

struct KeepAlivePacket {
    std::int64_t identifier;
};

}
