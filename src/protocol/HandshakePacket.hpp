#pragma once

#include "protocol/HandshakeIntent.hpp"

#include <cstdint>
#include <string>

namespace m1tmc {

struct HandshakePacket {
    std::int32_t protocol_version;
    std::string server_address;
    std::uint16_t server_port;
    HandshakeIntent intent;
};

}
