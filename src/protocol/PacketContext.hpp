#pragma once

#include "protocol/PacketDirection.hpp"
#include "protocol/ProtocolState.hpp"

#include <cstdint>

namespace m1tmc {

struct PacketContext {
    std::int32_t protocol_version;
    ProtocolState state;
    PacketDirection direction;
};

}
