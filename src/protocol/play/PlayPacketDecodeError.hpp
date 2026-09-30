#pragma once

namespace m1tmc {

enum class PlayPacketDecodeError {
    UnsupportedPacketContext,
    InvalidPacketData,
    UnexpectedPacketIdentifier,
    TrailingPacketData
};

}
