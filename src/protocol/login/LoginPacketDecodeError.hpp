#pragma once

namespace m1tmc {

enum class LoginPacketDecodeError {
    UnexpectedPacketIdentifier,
    InvalidPacketData,
    TrailingPacketData
};

}
