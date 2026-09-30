#pragma once

namespace m1tmc {

enum class PlayPacketTransformError {
    PacketDecodingFailed,
    PacketEncodingFailed,
    InvalidRuleDefinition,
    InvalidRuleResult
};

}
