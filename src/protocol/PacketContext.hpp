// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstdint>

namespace m1tmc {

enum class PacketDirection { ClientToServer, ServerToClient };

enum class ProtocolState { Handshake, Status, Login, Configuration, Play };

struct PacketContext {
    std::int32_t protocol_version;
    ProtocolState state;
    PacketDirection direction;
};

}
