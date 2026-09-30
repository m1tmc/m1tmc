#pragma once

namespace m1tmc {

enum class PlayPacketTransformApplyError {
    InvalidTransformResult,
    PacketEncodingFailed,
    PacketCompressionFailed
};

}
