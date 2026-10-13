#pragma once

namespace m1tmc {

enum class MinecraftFrameDecodeError {
    InvalidPacketLength,
    PacketTooLarge,
    MalformedVarInt,
    BufferLimitReached
};

}
