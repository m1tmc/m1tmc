#pragma once

namespace m1tmc {

enum class HandshakePacketDecodeError {
    UnexpectedPacketIdentifier,
    InvalidPacketData,
    InvalidIntent,
    TrailingPacketData
};

}
