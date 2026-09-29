#pragma once

namespace m1tmc {

enum class PlayPacketDecodeError {
    InvalidPacketData,
    UnexpectedPacketIdentifier,
    TrailingPacketData
};

}
