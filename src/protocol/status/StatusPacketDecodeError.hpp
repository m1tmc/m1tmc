#pragma once

namespace m1tmc {

enum class StatusPacketDecodeError {
    UnexpectedPacketIdentifier,
    InvalidPacketData,
    TrailingPacketData
};

}
