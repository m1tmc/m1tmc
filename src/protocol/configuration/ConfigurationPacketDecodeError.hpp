#pragma once

namespace m1tmc {

enum class ConfigurationPacketDecodeError {
    InvalidPacketData,
    UnexpectedPacketIdentifier,
    TrailingPacketData,
    UnsupportedPacketContext
};

}
